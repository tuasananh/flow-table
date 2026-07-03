#ifndef FLOW_TABLE_H
#define FLOW_TABLE_H

#include <generic/rte_byteorder.h>
#include <rte_common.h>
#include <rte_hash.h>
#include <rte_mbuf_core.h>
#include <rte_mempool.h>
#include <rte_rcu_qsbr.h>
#include <rte_spinlock.h>
#include <stdatomic.h>
#include <stdint.h>

/**
 * @struct flow_key
 * @brief 5-Tuple network identifier uniquely matching an IPv4/IPv6 packet flow.
 *
 * All IP addresses and ports are stored in Network Byte Order.
 */
typedef struct flow_key {
  /** Source IP address */
  rte_be32_t src_ip;
  /** Destination IP address */
  rte_be32_t dst_ip;
  /** Source L4 port */
  rte_be16_t src_port;
  /** Destination L4 port */
  rte_be16_t dst_port;
  /** L4 IP Protocol ID */
  uint8_t protocol;
  /** Explicit padding to ensure 16-byte structure size and alignment */
  uint8_t padding[3];
} flow_key_t;

/**
 * @brief Parse a DPDK message buffer and extract its 5-tuple flow key.
 *
 * @note For fields that are not present in the packet (e.g., ports for
 * non-TCP/UDP protocols like ICMP), they default to 0.
 *
 * @param[in] m Pointer to the DPDK mbuf containing the packet.
 * @return The extracted 5-tuple flow key. Returns a zeroed key for non-IP
 * traffic.
 */
flow_key_t extract_flow_key_from_mbuf(struct rte_mbuf* m);

#define FLOW_STATE_ACTIVE 0
#define FLOW_STATE_CLOSING 1

/**
 * @struct flow_entry
 * @brief State tracking and telemetry data stored for a recorded network flow.
 *
 * Tracks the flow's life timestamps (using CPU TSC cycle counters) and metrics
 * (packet and byte counters). These metrics are modified concurrently by worker
 * cores using atomic instructions.
 */
typedef struct flow_entry {
  /** Source IP address */
  rte_be32_t src_ip;
  /** Destination IP address */
  rte_be32_t dst_ip;
  /** Source L4 port */
  rte_be16_t src_port;
  /** Destination L4 port */
  rte_be16_t dst_port;
  /** L4 IP Protocol ID */
  uint8_t protocol;
  /** Pinned Worker thread index for Flow Affinity */
  uint8_t worker_id;
  /** Flow status state (e.g., FLOW_STATE_ACTIVE) */
  uint8_t state;
  /** Padding for structure alignment and cache boundary */
  uint8_t padding;
  /** Timestamp when the flow was created (TSC cycles) */
  uint64_t created_at_tsc;
  /** Timestamp of the last packet seen (TSC cycles) */
  uint64_t last_seen_at_tsc;
  /** Total packets processed in this flow (Atomic) */
  _Atomic uint64_t pkt_count;
  /** Total bytes processed in this flow (Atomic) */
  _Atomic uint64_t byte_count;
} __rte_cache_aligned flow_entry_t;  // Aligned to cache to avoid false sharing

/**
 * @struct flow_table_stats
 * @brief Aggregated operational statistics for a flow table instance.
 */
typedef struct flow_table_stats {
  /** Number of flows currently active in the table */
  uint64_t active_flows;
  /** Total flows created since table instantiation */
  uint64_t created_flows;
  /** Total flows deleted (manual + timed out) */
  uint64_t deleted_flows;
  /** Total flows deleted due to timeout/aging */
  uint64_t timeout_flows;
} flow_table_stats_t;

/**
 * @brief Opaque structure representing the Flow Table instance.
 *
 * The underlying representation (backing hash table, mempool, locks)
 * is kept hidden to enforce encapsulation.
 */
typedef struct flow_table {
  /** Backing DPDK hash table index */
  struct rte_hash* hash_table;
  /** Mempool for allocating flow_entry_t blocks */
  struct rte_mempool* flow_entry_pool;
  /** RCU context for lock-free reclamation of deleted entries */
  struct rte_rcu_qsbr* rcu_qsbr;

  /** Timeout threshold in CPU TSC cycles */
  uint64_t timeout_cycles;

  /** Number of flows currently active in the table (Atomic) */
  _Atomic uint64_t active_flows;
  /** Total flows created since instantiation (Atomic) */
  _Atomic uint64_t created_flows;
  /** Total flows deleted (Atomic) */
  _Atomic uint64_t deleted_flows;
  /** Total flows deleted due to timeout/aging (Atomic) */
  _Atomic uint64_t timeout_flows;

  /** Write lock to synchronize concurrent additions and deletions */
  rte_spinlock_t write_lock;
  /** Sizing capacity of the hash table */
  uint32_t capacity;
} flow_table_t;

/**
 * @brief Allocate and initialize a new Flow Table instance on a specific
 * socket.
 *
 * Sets up the underlying hash index and mempools needed for storing flow
 * records on a specific NUMA socket for memory-affinity optimization.
 *
 * @param capacity Sizing capacity (number of active flow entries).
 * @param socket_id The target NUMA socket ID where memory should be allocated.
 *                  Use SOCKET_ID_ANY (-1) to allocate on any available socket.
 * @param flow_timeout_seconds The timeout for aged flow deletion in seconds.
 * @return Pointer to the newly allocated flow table instance.
 * @return NULL if allocation fails due to memory exhaustion.
 */
flow_table_t* flow_table_new(uint32_t capacity, int socket_id,
                             uint64_t flow_timeout_seconds);

/**
 * @brief Safely destroy and release a Flow Table instance and all its contents.
 *
 * @param[in,out] table Pointer to the flow table instance to delete.
 */
void flow_table_free(flow_table_t* table);

/**
 * @brief Find an entry in the Flow Table matching a 5-tuple key.
 *
 * Performs a lock-free/concurrent search for the 5-tuple key in the hash table.
 * If found, retrieves the associated `flow_entry_t` object.
 *
 * @warning This function is on the fast-path. The caller must guarantee that
 * table, key, and out_entry are not NULL. Passing NULL pointers will result
 * in undefined behavior / segmentation faults.
 *
 * @param[in] table Pointer to the flow table instance.
 * @param[in] key Pointer to the 5-tuple flow key.
 * @param[out] out_entry Double pointer to store the address of the found flow
 * entry.
 *
 * @return >= 0 representing the internal hash index on success (entry found).
 * @return -ENOENT if the key is not present in the flow table.
 */
static inline int flow_table_lookup(flow_table_t* table, const flow_key_t* key,
                                    flow_entry_t** out_entry) {
  return rte_hash_lookup_data(table->hash_table, key, (void**)out_entry);
}

/**
 * @brief Perform bulk/batch lookup for a list of flow keys.
 *
 * Parallelizes the lookup of multiple keys using software memory prefetching
 * and CPU SIMD operations to maximize DPDK packet processing throughput.
 *
 * @warning This function is on the fast-path. The caller must guarantee that
 * table, keys, and out_entries are not NULL. Passing NULL pointers will result
 * in undefined behavior / segmentation faults.
 *
 * @warning The batch size `count` must not exceed `RTE_HASH_LOOKUP_BULK_MAX`
 * (64). Passing a count larger than 64 will result in a DPDK library error
 * (-EINVAL).
 *
 * @param[in] table Pointer to the flow table instance.
 * @param[in] keys Array of pointers to flow_key_t.
 * @param[in] num_keys Number of keys in the batch. Must be <= 64.
 * @param[out] hit_mask Pointer to a bitmask where bits set to 1 represent key
 * hits.
 * @param[out] out_entries Array to store the addresses of the found flow
 * entries.
 *
 * @return 0 on success.
 */
static inline int flow_table_lookup_bulk(flow_table_t* table,
                                         const flow_key_t** keys,
                                         uint32_t num_keys, uint64_t* hit_mask,
                                         flow_entry_t** out_entries) {
  return rte_hash_lookup_bulk_data(table->hash_table, (const void**)keys,
                                   num_keys, hit_mask, (void**)out_entries);
}

/**
 * @brief Create and insert a new flow into the Flow Table.
 *
 * Allocates a new `flow_entry_t` from the mempool, populates its metadata, and
 * inserts the key-data pair into the hash table.
 *
 * @note This function is NOT thread-safe for concurrent additions. It must
 * only be called by a single writer thread (e.g., the RX/Dispatcher thread).
 *
 * @warning The caller must guarantee that table, key, and out_entry are not
 * NULL. Passing NULL pointers will result in undefined behavior / segmentation
 * faults.
 *
 * @warning The caller is responsible for ensuring that the key does not already
 * exist in the flow table (typically by calling flow_table_lookup first) before
 * calling this function. Passing a duplicate key will result in undefined
 * behavior and memory leaks.
 *
 * @param[in,out] table Pointer to the flow table instance.
 * @param[in] key Pointer to the 5-tuple flow key.
 * @param[in] worker_id Pinned Worker Core ID for flow routing.
 * @param[out] out_entry Double pointer to store the address of the newly
 * inserted entry.
 *
 * @return 0 on successful insertion.
 * @return -ENOENT if the mempool is exhausted
 * @return -ENOSPC if the hash table is full
 */
int flow_table_add(flow_table_t* table, flow_key_t* key, uint8_t worker_id,
                   flow_entry_t** out_entry);

/**
 * @brief Retrieve aggregated telemetry statistics for the Flow Table.
 *
 * @param[in] table Pointer to the flow table instance.
 * @param[out] stats Pointer to the statistics structure to populate.
 * @return 0 on success, negative error code on failure.
 */
int flow_table_get_stats(flow_table_t* table, flow_table_stats_t* stats);

/**
 * @brief Perform chunked periodic aging cleanup of timed-out flow entries.
 *
 * Iterates through a portion of the flow table starting at `next_index` up to
 * `chunk_size` slots, identifies active flows that have exceeded the timeout
 * period, and queues them for RCU-based safe reclamation.
 *
 * @param[in,out] table Pointer to the flow table instance.
 * @param[in,out] next_index Pointer to the starting index of the iteration
 * chunk.
 * @param[in] chunk_size The number of slots to scan in this run.
 * @return 0 on success, negative error code on failure.
 */
int flow_table_aging_cleanup_chunk(flow_table_t* table, uint32_t* next_index,
                                   uint32_t chunk_size);

/**
 * @brief Register a thread to report its quiescent state on a Flow Table's RCU
 * context.
 *
 * @param table Pointer to the flow table instance.
 * @param thread_id Thread index between 0 and max_threads - 1.
 * @return 0 on success, negative error code on failure.
 */
static inline int flow_table_register_thread(flow_table_t* table,
                                             unsigned int thread_id) {
  return rte_rcu_qsbr_thread_register(table->rcu_qsbr, thread_id);
}

/**
 * @brief Unregister a thread from the RCU quiescent state tracking.
 *
 * @param table Pointer to the flow table instance.
 * @param thread_id Thread index to unregister.
 * @return 0 on success, negative error code on failure.
 */
static inline int flow_table_unregister_thread(flow_table_t* table,
                                               unsigned int thread_id) {
  return rte_rcu_qsbr_thread_unregister(table->rcu_qsbr, thread_id);
}

/**
 * @brief Mark a registered thread as online (active reader).
 *
 * @param table Pointer to the flow table instance.
 * @param thread_id Thread index to set online.
 */
static inline void flow_table_thread_online(flow_table_t* table,
                                            unsigned int thread_id) {
  rte_rcu_qsbr_thread_online(table->rcu_qsbr, thread_id);
}

/**
 * @brief Mark a registered thread as offline (inactive reader).
 *
 * @param table Pointer to the flow table instance.
 * @param thread_id Thread index to set offline.
 */
static inline void flow_table_thread_offline(flow_table_t* table,
                                             unsigned int thread_id) {
  rte_rcu_qsbr_thread_offline(table->rcu_qsbr, thread_id);
}

/**
 * @brief Report a quiescent state for a registered thread.
 *
 * @param table Pointer to the flow table instance.
 * @param thread_id Thread index reporting the quiescent state.
 */
static inline void flow_table_quiescent_state(flow_table_t* table,
                                              unsigned int thread_id) {
  rte_rcu_qsbr_quiescent(table->rcu_qsbr, thread_id);
}

#endif /* FLOW_TABLE_H */
