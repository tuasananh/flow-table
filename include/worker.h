#ifndef WORKER_H
#define WORKER_H

#include <rte_common.h>
#include <rte_ring.h>
#include <rte_ring_core.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>

#include "flow_table.h"

/**
 * @enum traffic_type
 * @brief Enumeration of supported traffic classification protocols.
 */
typedef enum {
  /** HTTP traffic (TCP Port 80) */
  TRAFFIC_HTTP = 0,
  /** HTTPS traffic (TCP Port 443) */
  TRAFFIC_HTTPS,
  /** DNS traffic (UDP Port 53) */
  TRAFFIC_DNS,
  /** Generic TCP traffic */
  TRAFFIC_TCP,
  /** Generic UDP traffic */
  TRAFFIC_UDP,
  /** Other/unclassified traffic types */
  TRAFFIC_OTHER,
  /** Total number of traffic types */
  TRAFFIC_TYPE_COUNT
} traffic_type_t;

/**
 * @struct worker_stats
 * @brief Thread-local statistics counters for a worker.
 *
 * Aligned to the cache line size to prevent false sharing when multiple cores
 * are active and telemetry metrics are queried by the master core.
 */
typedef struct worker_stats {
  /** Total packets successfully dequeued from the ring buffer */
  uint64_t received_packets;
  /** Total packets forwarded successfully to the NIC */
  uint64_t forwarded_packets;
  /** Total packets dropped by the SPI rules engine */
  uint64_t rule_dropped_packets;

  /** Total packets dropped because NIC TX hardware queue was full */
  uint64_t tx_queue_dropped_packets;
  /** Total bytes processed by this worker */
  uint64_t total_bytes;

  /** Packet counters per traffic protocol type */
  uint64_t traffic[TRAFFIC_TYPE_COUNT];
} __rte_cache_aligned worker_stats_t;

#include "spi_rules.h"

/**
 * @struct worker
 * @brief Structure encapsulating the configuration and state of a worker lcore.
 */
typedef struct worker {
  /** Numerical worker index (0 to N-1) */
  uint8_t worker_id;
  /** Assigned DPDK logical core ID (lcore affinity) */
  unsigned int lcore_id;
  /** NUMA socket ID where the lcore resides */
  unsigned int socket_id;
  /** Assigned transmission (TX) port ID */
  uint16_t tx_port_id;

  /** SPSC ring buffer for receiving packets from the Dispatcher */
  struct rte_ring* rx_ring;
  /** Reference to the shared flow table instance */
  flow_table_t* flow_table;
  /** Reference to the shared rule engine instance */
  spi_rule_engine_t* rule_engine;

  /** Atomic flag indicator to stop packet processing loop */
  atomic_bool should_stop;

  /** Cache-aligned thread-local statistics counters */
  worker_stats_t stats;
} __rte_cache_aligned worker_t;

/**
 * @brief Create and initialize a new worker context.
 *
 * This is NUMA-aware. It will dynamically query the socket ID of the designated
 * lcore_id and allocate the SPSC ring buffer on that local NUMA socket.
 *
 * @param worker_id The designated index of the worker.
 * @param lcore_id The target logical core ID to pin the worker thread.
 * @param flow_table Pointer to the shared flow table instance.
 * @param rule_engine Pointer to the shared rules engine instance.
 * @param ring_size Size of the SPSC packet ring (must be a power of 2).
 * @param tx_port_id The assigned TX port ID.
 * @return Pointer to the allocated worker context, or NULL on failure.
 */
worker_t* worker_new(uint8_t worker_id, unsigned int lcore_id,
                     flow_table_t* flow_table, spi_rule_engine_t* rule_engine,
                     unsigned int ring_size, uint16_t tx_port_id);

/**
 * @brief Safely release the worker context and its ring buffer resources.
 *
 * @param worker Pointer to the worker instance.
 */
void worker_free(worker_t* worker);

/**
 * @brief The entrypoint function to run on the remote lcore.
 *
 * Wraps the worker's processing loop. It should be passed to
 * rte_eal_remote_launch.
 *
 * @param arg Pointer to the worker_t context.
 * @return 0 on successful thread termination.
 */
int worker_process_loop(void* arg);

/**
 * @brief Retrieve a snapshot of the worker's local statistics.
 *
 * @param worker Pointer to the worker instance.
 * @param out_stats Pointer to the structure to write stats to.
 */
void worker_get_stats(const worker_t* worker, worker_stats_t* out_stats);

/**
 * @brief Reset the worker's statistics counters to 0.
 *
 * @param worker Pointer to the worker instance.
 */
void worker_clear_stats(worker_t* worker);

/**
 * @brief Initialize worker group contexts.
 *
 * Scans the CPU coremask, maps physical worker cores, and allocations their
 * contexts.
 *
 * @param workers Array of worker pointers.
 * @param worker_rings Array of worker ring pointers.
 * @param num_workers Pointer to count of workers.
 * @param table Flow table pointer.
 * @param rule_engine Rules engine pointer.
 * @param port_id TX port ID.
 * @return 0 on success, negative error code on failure.
 */
int worker_group_init(worker_t** workers, struct rte_ring** worker_rings,
                      uint16_t* num_workers, flow_table_t* table,
                      spi_rule_engine_t* rule_engine, uint16_t port_id);

/**
 * @brief Stop worker group loops.
 *
 * Signals all workers to exit their packet processing loops.
 *
 * @param workers Array of worker contexts.
 * @param num_workers Number of workers in the group.
 */
void worker_group_shutdown(worker_t** workers, uint16_t num_workers);

#endif /* WORKER_H */
