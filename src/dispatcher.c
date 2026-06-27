#include "dispatcher.h"

#include <asm-generic/errno-base.h>
#include <rte_branch_prediction.h>
#include <rte_byteorder.h>
#include <rte_cycles.h>
#include <rte_ether.h>
#include <rte_ip4.h>
#include <rte_mbuf.h>
#include <rte_mbuf_core.h>
#include <rte_ring.h>
#include <rte_ring_core.h>
#include <stdint.h>
#include <string.h>

#include "flow_table.h"

int dispatch_packet_burst(flow_table_t* table, struct rte_mbuf** pkts,
                          uint16_t nb_pkts, struct rte_ring** worker_rings,
                          uint16_t num_workers, dispatcher_stats_t* stats) {
  if (unlikely(table == NULL || pkts == NULL || nb_pkts == 0 ||
               worker_rings == NULL || num_workers == 0)) {
    return -EINVAL;
  }

  // 1. Extract flow keys and prepare parallel lookup
  flow_key_t keys[nb_pkts];
  const flow_key_t* key_ptrs[nb_pkts];
  for (uint16_t i = 0; i < nb_pkts; i++) {
    keys[i] = extract_flow_key_from_mbuf(pkts[i]);
    key_ptrs[i] = &keys[i];
  }

  // 2. Perform bulk lookup on the flow table
  uint64_t hit_mask = 0;
  flow_entry_t* entries[nb_pkts];
  memset((void*)entries, 0, sizeof(entries));

  int ret =
      flow_table_lookup_bulk(table, key_ptrs, nb_pkts, &hit_mask, entries);
  if (unlikely(ret < 0)) {
    rte_pktmbuf_free_bulk(pkts, nb_pkts);
    return ret;
  }

  // 3. Resolve targets (hits vs misses)
  uint8_t target_workers[nb_pkts];
  uint64_t current_tsc = rte_get_tsc_cycles();

  for (uint16_t i = 0; i < nb_pkts; i++) {
    if (hit_mask & (1ULL << i)) {
      // Hit: retrieve target worker and update timestamp
      entries[i]->last_seen_at_tsc = current_tsc;
      target_workers[i] = entries[i]->worker_id;
    } else {
      // Miss: calculate target worker using Source IP % num_workers
      uint32_t src_ip_host = rte_be_to_cpu_32(keys[i].src_ip);
      uint8_t worker_id = 0;
      if (unlikely(src_ip_host == 0)) {
        worker_id =
            (pkts[i]->hash.rss > 0) ? (pkts[i]->hash.rss % num_workers) : 0;
      } else {
        worker_id = src_ip_host % num_workers;
      }

      ret = flow_table_add(table, &keys[i], worker_id, &entries[i]);
      if (ret == -EEXIST) {
        target_workers[i] = entries[i]->worker_id;
        // Don't have to update last_seen_at_tsc since we know it was updated at
        // this point already
      } else if (unlikely(ret < 0)) {
        // If flow table insertion fails, mark target_workers[i] as invalid so
        // we drop it
        target_workers[i] = UINT8_MAX;
      } else {
        target_workers[i] = worker_id;
      }
    }
  }

  // 4. Enqueue packets to target worker rings directly
  uint16_t total_routed = 0;
  uint16_t total_dropped = 0;

  for (uint16_t i = 0; i < nb_pkts; i++) {
    uint8_t w = target_workers[i];
    if (unlikely(w == UINT8_MAX)) {
      rte_pktmbuf_free(pkts[i]);
      total_dropped++;
      continue;
    }

    int err = rte_ring_enqueue(worker_rings[w], pkts[i]);
    if (unlikely(err < 0)) {
      rte_pktmbuf_free(pkts[i]);
      total_dropped++;
    } else {
      total_routed++;
    }
  }

  if (stats != NULL) {
    stats->routed_packets += total_routed;
    stats->ring_full_dropped_packets += total_dropped;
  }

  return total_routed;
}
