#include "worker.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <rte_branch_prediction.h>
#include <rte_build_config.h>
#include <rte_byteorder.h>
#include <rte_errno.h>
#include <rte_ethdev.h>
#include <rte_lcore.h>
#include <rte_log.h>
#include <rte_malloc.h>
#include <rte_mbuf.h>
#include <rte_ring.h>
#include <rte_ring_core.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>

#include "common.h"
#include "flow_table.h"
#include "spi_rules.h"

enum {
  HTTP_PORT_BE = RTE_BE16(80),
  HTTPS_PORT_BE = RTE_BE16(443),
  DNS_PORT_BE = RTE_BE16(53),
  IP_LEN = 16
};

worker_t* worker_new(uint8_t worker_id, unsigned int lcore_id,
                     flow_table_t* flow_table, spi_rule_engine_t* rule_engine,
                     unsigned int ring_size, uint16_t tx_port_id) {
  if (flow_table == NULL) {
    rte_errno = EINVAL;
    return NULL;
  }

  // Ring size must be a power of two
  if (ring_size == 0 || (ring_size & (ring_size - 1)) != 0) {
    rte_errno = EINVAL;
    return NULL;
  }

  unsigned int socket_id = rte_lcore_to_socket_id(lcore_id);

  worker_t* w = rte_zmalloc_socket("worker", sizeof(worker_t),
                                   RTE_CACHE_LINE_SIZE, (int)socket_id);
  if (w == NULL) {
    return NULL;
  }

  if (!rte_eth_dev_is_valid_port(tx_port_id)) {
    rte_free(w);
    rte_errno = ENODEV;
    return NULL;
  }

  w->worker_id = worker_id;
  w->lcore_id = lcore_id;
  w->socket_id = socket_id;
  w->flow_table = flow_table;
  w->rule_engine = rule_engine;
  w->tx_port_id = tx_port_id;
  atomic_init(&w->should_stop, false);

  // Generate unique name for the SPSC ring to avoid collisions
  char ring_name[RTE_RING_NAMESIZE];
  (void)snprintf(ring_name, sizeof(ring_name), "wrk_ring_%u", worker_id);

  // Create single-producer, single-consumer ring
  w->rx_ring = rte_ring_create(ring_name, ring_size, (int)socket_id,
                               RING_F_SP_ENQ | RING_F_SC_DEQ);
  if (w->rx_ring == NULL) {
    rte_free(w);
    return NULL;
  }

  return w;
}

void worker_free(worker_t* worker) {
  if (worker == NULL) {
    return;
  }

  // Free ring buffer
  if (worker->rx_ring != NULL) {
    rte_ring_free(worker->rx_ring);
  }

  // Free context
  rte_free(worker);
}

static inline void classify_traffic(worker_t* worker, flow_key_t* key) {
  // Classify traffic
  if (key->protocol == IPPROTO_TCP) {
    worker->stats.traffic[TRAFFIC_TCP]++;
    if (key->dst_port == HTTP_PORT_BE) {
      worker->stats.traffic[TRAFFIC_HTTP]++;
    } else if (key->dst_port == HTTPS_PORT_BE) {
      worker->stats.traffic[TRAFFIC_HTTPS]++;
    }
  } else if (key->protocol == IPPROTO_UDP) {
    worker->stats.traffic[TRAFFIC_UDP]++;
    if (key->dst_port == DNS_PORT_BE) {
      worker->stats.traffic[TRAFFIC_DNS]++;
    }
  } else {
    worker->stats.traffic[TRAFFIC_OTHER]++;
  }
}

int worker_process_loop(void* arg) {
  worker_t* worker = (worker_t*)arg;
  if (worker == NULL) {
    return -1;
  }

  const uint32_t BURST_SIZE = 32;
  struct rte_mbuf* bufs[BURST_SIZE];

  while (!atomic_load_explicit(&worker->should_stop, memory_order_relaxed)) {
    // Dequeue a burst of packets from SPSC ring
    unsigned int nb_rx =
        rte_ring_dequeue_burst(worker->rx_ring, (void**)bufs, BURST_SIZE, NULL);

    if (nb_rx == 0) {
      // Since packets are nor arriving yet, we pause to save CPU power and
      // yield physical execution units to sibling hyperthreads
      rte_pause();
      continue;
    }

    worker->stats.received_packets += nb_rx;

    struct rte_mbuf* tx_bufs[BURST_SIZE];
    unsigned int tx_count = 0;

    for (unsigned int i = 0; i < nb_rx; i++) {
      struct rte_mbuf* m = bufs[i];
      worker->stats.total_bytes += m->pkt_len;

      // Extract 5-tuple flow key for classification and SPI rule matching
      flow_key_t key = extract_flow_key_from_mbuf(m);

      // SPI Rule Engine Matching
      spi_action_t action = SPI_ACTION_FORWARD;
      char matched_rule_name[MAX_RULE_NAME_LENGTH] = "";
      if (worker->rule_engine != NULL) {
        action =
            spi_rule_engine_match(worker->rule_engine, &key, matched_rule_name,
                                  sizeof(matched_rule_name));
      }

      if (action == SPI_ACTION_DROP) {
        worker->stats.rule_dropped_packets++;
        rte_pktmbuf_free(m);
        continue;
      }

      classify_traffic(worker, &key);

      if (action == SPI_ACTION_LOG) {
        char src_ip_str[IP_LEN];
        char dst_ip_str[IP_LEN];
        struct in_addr src_addr = {.s_addr = key.src_ip};
        struct in_addr dst_addr = {.s_addr = key.dst_ip};
        (void)inet_ntop(AF_INET, &src_addr, src_ip_str, sizeof(src_ip_str));
        (void)inet_ntop(AF_INET, &dst_addr, dst_ip_str, sizeof(dst_ip_str));

        RTE_LOG(INFO, USER1, "SPI MATCH LOG: [%s] Proto=%u %s:%u -> %s:%u\n",
                matched_rule_name, key.protocol, src_ip_str,
                rte_be_to_cpu_16(key.src_port), dst_ip_str,
                rte_be_to_cpu_16(key.dst_port));
      }

      tx_bufs[tx_count++] = m;
    }

    if (likely(tx_count > 0)) {
      uint16_t sent =
          rte_eth_tx_burst(worker->tx_port_id, 0, tx_bufs, tx_count);
      worker->stats.forwarded_packets += sent;
      if (unlikely(sent < tx_count)) {
        unsigned int dropped = tx_count - sent;
        worker->stats.tx_queue_dropped_packets += dropped;
        for (unsigned int i = sent; i < tx_count; i++) {
          rte_pktmbuf_free(tx_bufs[i]);
        }
      }
    }
  }

  return 0;
}

void worker_get_stats(const worker_t* worker, worker_stats_t* out_stats) {
  if (worker != NULL && out_stats != NULL) {
    memcpy(out_stats, &worker->stats, sizeof(worker_stats_t));
  }
}

void worker_clear_stats(worker_t* worker) {
  if (worker != NULL) {
    memset(&worker->stats, 0, sizeof(worker_stats_t));
  }
}

int worker_group_init(worker_t** workers, struct rte_ring** worker_rings,
                      uint16_t* num_workers, flow_table_t* table,
                      spi_rule_engine_t* rule_engine, uint16_t port_id) {
  unsigned int lcore_id;
  uint16_t worker_idx = 0;
  const unsigned int RING_SIZE = 1024;

  RTE_LCORE_FOREACH_WORKER(lcore_id) {
    if (worker_idx >= *num_workers) {
      break;
    }

    workers[worker_idx] = worker_new(worker_idx, lcore_id, table, rule_engine,
                                     RING_SIZE, port_id);
    if (workers[worker_idx] == NULL) {
      (void)fprintf(stderr, "Cannot create worker context for index %u\n",
                    worker_idx);
      return -1;
    }
    worker_rings[worker_idx] = workers[worker_idx]->rx_ring;
    worker_idx++;
  }

  if (worker_idx < *num_workers) {
    printf(
        "Warning: Requested %u workers but only %u worker cores are available. "
        "Adjusting to %u workers.\n",
        *num_workers, worker_idx, worker_idx);
    *num_workers = worker_idx;
  }

  if (*num_workers == 0) {
    (void)fprintf(stderr,
                  "No worker cores available. Specify more cores using -l "
                  "option.\n");
    return -1;
  }
  return 0;
}

void worker_group_shutdown(worker_t** workers, uint16_t num_workers) {
  printf("\nShutting down workers...\n");
  for (uint16_t i = 0; i < num_workers; i++) {
    if (workers[i] != NULL) {
      atomic_store_explicit(&workers[i]->should_stop, true,
                            memory_order_relaxed);
    }
  }
}
