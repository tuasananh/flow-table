#include "dispatcher.h"

#include <rte_branch_prediction.h>
#include <rte_build_config.h>
#include <rte_byteorder.h>
#include <rte_ethdev.h>
#include <rte_malloc.h>
#include <rte_mbuf.h>
#include <rte_mbuf_core.h>
#include <rte_ring.h>
#include <rte_ring_core.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <string.h>

#include "common.h"
#include "flow_table.h"

dispatcher_t* dispatcher_new(flow_table_t* table,
                             struct rte_ring** worker_rings,
                             uint16_t num_workers, uint16_t rx_port_id,
                             int socket_id, unsigned int rcu_thread_id) {
  if (unlikely(table == NULL || worker_rings == NULL || num_workers == 0)) {
    return NULL;
  }

  dispatcher_t* d = rte_zmalloc_socket("dispatcher", sizeof(dispatcher_t),
                                       RTE_CACHE_LINE_SIZE, socket_id);
  if (d == NULL) {
    return NULL;
  }

  d->table = table;
  d->worker_rings = worker_rings;
  d->num_workers = num_workers;
  d->rx_port_id = rx_port_id;
  d->rcu_thread_id = rcu_thread_id;

  return d;
}

void dispatcher_free(dispatcher_t* dispatcher) {
  if (dispatcher != NULL) {
    rte_free(dispatcher);
  }
}

int dispatch_packet_burst(dispatcher_t* dispatcher, struct rte_mbuf** pkts,
                          uint16_t nb_pkts) {
  if (unlikely(dispatcher == NULL || pkts == NULL || nb_pkts == 0)) {
    return -EINVAL;
  }

  dispatcher->stats.received_packets += nb_pkts;

  // Extract flow keys and prepare parallel lookup
  flow_key_t keys[nb_pkts];
  const flow_key_t* key_ptrs[nb_pkts];
  for (uint16_t i = 0; i < nb_pkts; i++) {
    keys[i] = extract_flow_key_from_mbuf(pkts[i]);
    key_ptrs[i] = &keys[i];
  }

  // Perform bulk lookup on the flow table
  uint64_t hit_mask = 0;
  flow_entry_t* entries[nb_pkts];
  memset((void*)entries, 0, sizeof(entries));

  int ret = flow_table_lookup_bulk(dispatcher->table, key_ptrs, nb_pkts,
                                   &hit_mask, entries);
  if (unlikely(ret < 0)) {
    rte_pktmbuf_free_bulk(pkts, nb_pkts);
    return ret;
  }

  // Resolve targets and enqueue in a single loop
  uint16_t total_routed = 0;
  uint16_t total_dropped = 0;
  uint64_t current_tsc = rte_get_tsc_cycles();

  for (uint16_t i = 0; i < nb_pkts; i++) {
    uint8_t worker_id = 0;
    if (hit_mask & (1ULL << i)) {
      // Hit: retrieve target worker and update timestamp
      entries[i]->last_seen_at_tsc = current_tsc;
      worker_id = entries[i]->worker_id;
    } else {
      // Miss: calculate target worker using Source IP % num_workers
      uint32_t src_ip_host = rte_be_to_cpu_32(keys[i].src_ip);
      if (unlikely(src_ip_host == 0)) {
        worker_id = (pkts[i]->hash.rss > 0)
                        ? (pkts[i]->hash.rss % dispatcher->num_workers)
                        : 0;
      } else {
        worker_id = src_ip_host % dispatcher->num_workers;
      }

      ret = flow_table_add(dispatcher->table, &keys[i], worker_id, &entries[i]);
      if (ret == -EEXIST) {
        worker_id = entries[i]->worker_id;
      } else if (unlikely(ret < 0)) {
        // If flow table insertion fails, drop the packet
        rte_pktmbuf_free(pkts[i]);
        total_dropped++;
        continue;
      }
    }

    atomic_fetch_add_explicit(&entries[i]->pkt_count, 1, memory_order_relaxed);
    atomic_fetch_add_explicit(&entries[i]->byte_count, pkts[i]->pkt_len,
                              memory_order_relaxed);

    int err = rte_ring_enqueue(dispatcher->worker_rings[worker_id], pkts[i]);
    if (unlikely(err < 0)) {
      rte_pktmbuf_free(pkts[i]);
      total_dropped++;
      dispatcher->stats.worker_ring_dropped_packets[worker_id]++;
    } else {
      total_routed++;
    }
  }

  dispatcher->stats.routed_packets += total_routed;
  dispatcher->stats.ring_full_dropped_packets += total_dropped;

  return total_routed;
}

void dispatcher_loop(dispatcher_t* dispatcher,
                     volatile _Atomic sig_atomic_t const* force_quit) {
  // Register dispatcher thread with RCU QSBR context
  (void)flow_table_register_thread(dispatcher->table,
                                   dispatcher->rcu_thread_id);
  flow_table_thread_online(dispatcher->table, dispatcher->rcu_thread_id);

  while (atomic_load_explicit(force_quit, memory_order_relaxed) == 0) {
    struct rte_mbuf* bufs[BURST_SIZE];
    const uint16_t nb_rx =
        rte_eth_rx_burst(dispatcher->rx_port_id, 0, bufs, BURST_SIZE);

    if (nb_rx > 0) {
      dispatch_packet_burst(dispatcher, bufs, nb_rx);
    }

    // Report quiescent state to RCU
    flow_table_quiescent_state(dispatcher->table, dispatcher->rcu_thread_id);
  }

  flow_table_thread_offline(dispatcher->table, dispatcher->rcu_thread_id);
  (void)flow_table_unregister_thread(dispatcher->table,
                                     dispatcher->rcu_thread_id);
}

void dispatcher_clear_stats(dispatcher_t* dispatcher) {
  if (dispatcher != NULL) {
    dispatcher->stats.received_packets = 0;
    dispatcher->stats.routed_packets = 0;
    dispatcher->stats.ring_full_dropped_packets = 0;
    memset(dispatcher->stats.worker_ring_dropped_packets, 0,
           sizeof(dispatcher->stats.worker_ring_dropped_packets));
  }
}
