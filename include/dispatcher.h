#ifndef DISPATCHER_H
#define DISPATCHER_H

#include <stdint.h>
#include <rte_ring.h>
#include <rte_mbuf.h>
#include "flow_table.h"

/**
 * @brief Dispatcher-local statistics tracking.
 *
 * Placed in its own structure and cache-aligned to prevent false sharing
 * with worker cores.
 */
typedef struct dispatcher_stats {
  /** Total packets successfully routed to workers */
  uint64_t routed_packets;
  /** Total packets dropped because target worker's ring was full */
  uint64_t ring_full_dropped_packets;
} __rte_cache_aligned dispatcher_stats_t;

/**
 * @brief Dispatch a burst of incoming packets to worker rings while maintaining flow affinity.
 *
 * 1. Extracts flow keys from all packets in the burst.
 * 2. Performs a bulk lookup on the shared flow table.
 * 3. Identifies targets:
 *    - For hits: retrieves the assigned worker_id and updates last_seen_at_tsc.
 *    - For misses: calculates worker_id = (src_ip) % num_workers and inserts the flow.
 * 4. Groups packets by their target worker_id.
 * 5. Transmits packets to each worker's SPSC ring using rte_ring_enqueue_burst.
 * 6. Handles drops in bulk for any rings that are full, updating telemetry and freeing buffers.
 *
 * @param table Pointer to the shared flow table.
 * @param pkts Array of incoming packet mbufs.
 * @param nb_pkts Number of packets in the burst.
 * @param worker_rings Array of SPSC rings for workers.
 * @param num_workers Total number of worker threads.
 * @param stats Pointer to dispatcher-local stats structure.
 * @return Number of packets successfully routed on success (non-negative).
 * @return Negative error code on parameter validation failure.
 */
int dispatch_packet_burst(flow_table_t* table, struct rte_mbuf** pkts, uint16_t nb_pkts,
                          struct rte_ring** worker_rings, uint16_t num_workers,
                          dispatcher_stats_t* stats);

#endif /* DISPATCHER_H */
