#ifndef DISPATCHER_H
#define DISPATCHER_H

#include <rte_common.h>
#include <rte_mbuf.h>
#include <rte_mbuf_core.h>
#include <rte_ring.h>
#include <rte_ring_core.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>

#include "common.h"
#include "flow_table.h"

/**
 * @brief Dispatcher-local statistics tracking.
 *
 * Placed in its own structure and cache-aligned to prevent false sharing
 * with worker cores.
 */
typedef struct dispatcher_stats {
  /** Total packets received from the RX port */
  uint64_t received_packets;
  /** Total packets successfully routed to workers */
  uint64_t routed_packets;
  /** Total packets dropped because target worker's ring was full */
  uint64_t ring_full_dropped_packets;
  /** Per-worker ring dropped packets count */
  uint64_t worker_ring_dropped_packets[MAX_WORKERS];
} dispatcher_stats_t;

typedef struct dispatcher {
  /** Pointer to the shared flow table */
  flow_table_t* table;

  /** Array of SPSC rings for workers */
  struct rte_ring** worker_rings;
  /** Number of workers */
  uint16_t num_workers;

  /** Port id of the RX Ethernet device */
  uint16_t rx_port_id;

  /** RCU QSBR thread ID for the dispatcher */
  unsigned int rcu_thread_id;

  dispatcher_stats_t stats;
} __rte_cache_aligned dispatcher_t;

/**
 * @brief Create and initialize a new dispatcher context.
 *
 * Allocates the dispatcher structure on the local NUMA socket of the main lcore
 * and aligns it to the cache line boundary.
 *
 * @param table Reference to the shared flow table.
 * @param worker_rings Array of rings for worker cores.
 * @param num_workers Number of workers.
 * @param rx_port_id RX port ID.
 * @param socket_id NUMA socket ID for memory allocation.
 * @param rcu_thread_id RCU thread ID for the dispatcher.
 * @return Pointer to the allocated dispatcher context, or NULL on failure.
 */
dispatcher_t* dispatcher_new(flow_table_t* table,
                             struct rte_ring** worker_rings,
                             uint16_t num_workers, uint16_t rx_port_id,
                             int socket_id, unsigned int rcu_thread_id);

/**
 * @brief Safely release the dispatcher context.
 *
 * @param dispatcher Pointer to the dispatcher instance.
 */
void dispatcher_free(dispatcher_t* dispatcher);

/**
 * @brief Dispatch a burst of incoming packets to worker rings while maintaining
 * flow affinity.
 *
 * 1. Extracts flow keys from all packets in the burst.
 * 2. Performs a bulk lookup on the shared flow table.
 * 3. Identifies targets:
 *    - For hits: retrieves the assigned worker_id and updates last_seen_at_tsc.
 *    - For misses: calculates worker_id = (src_ip) % num_workers and inserts
 * the flow.
 * 4. Groups packets by their target worker_id.
 * 5. Transmits packets to each worker's SPSC ring using rte_ring_enqueue_burst.
 * 6. Handles drops in bulk for any rings that are full, updating telemetry and
 * freeing buffers.
 *
 * @param dispatcher The dispatcher to dispatch the packet mbufs.
 * @param pkts Array of incoming packet mbufs.
 * @param nb_pkts Number of packets in the burst.
 * @return Number of packets successfully routed on success (non-negative).
 * @return Negative error code on parameter validation failure.
 */
int dispatch_packet_burst(dispatcher_t* dispatcher, struct rte_mbuf** pkts,
                          uint16_t nb_pkts);

/**
 * @brief Main execution loop for the packet dispatcher thread.
 *
 * Runs continuously until force_quit is signaled. In each iteration, it:
 * 1. Pulls a burst of incoming packet mbufs from the RX Ethernet device.
 * 2. Routes them to designated worker rings using dispatch_packet_burst.
 *
 * @param dispatcher Pointer to the dispatcher instance.
 * @param force_quit Pointer to volatile signal flag to quit execution.
 */
void dispatcher_loop(dispatcher_t* dispatcher,
                     volatile _Atomic sig_atomic_t const* force_quit);

/**
 * @brief Reset the dispatcher's statistics counters to 0.
 *
 * @param dispatcher Pointer to the dispatcher instance.
 */
void dispatcher_clear_stats(dispatcher_t* dispatcher);

#endif /* DISPATCHER_H */
