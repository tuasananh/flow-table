#include <inttypes.h>
#include <rte_common.h>
#include <rte_eal.h>
#include <rte_ethdev.h>
#include <rte_ether.h>
#include <rte_launch.h>
#include <rte_lcore.h>
#include <rte_malloc.h>
#include <rte_mbuf.h>
#include <rte_mbuf_core.h>
#include <rte_mempool.h>
#include <rte_ring_core.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "aging.h"
#include "app_args.h"
#include "common.h"
#include "dispatcher.h"
#include "flow_table.h"
#include "spi_rules.h"
#include "worker.h"

static volatile sig_atomic_t force_quit = 0;

static void handle_signal(int sig) {
  if (sig == SIGINT || sig == SIGTERM) {
    force_quit = 1;
  }
}

static void init_port(uint16_t port_id, struct rte_mempool* mbuf_pool) {
  struct rte_eth_conf port_conf = {
      .rxmode = {.max_lro_pkt_size = RTE_ETHER_MAX_LEN}};

  const uint16_t nb_rx_queues = 1;
  const uint16_t nb_tx_queues = 1;

  // Configure the Ethernet device
  int ret =
      rte_eth_dev_configure(port_id, nb_rx_queues, nb_tx_queues, &port_conf);

  if (ret != 0) {
    rte_exit(EXIT_FAILURE, "Can't configure device: err=%d, port=%u\n", ret,
             port_id);
  }

  // Setup RX Queue
  for (uint16_t q = 0; q < nb_rx_queues; q++) {
    const uint16_t nb_rx_desc = 1024;

    ret =
        rte_eth_rx_queue_setup(port_id, q, nb_rx_desc,
                               rte_eth_dev_socket_id(port_id), NULL, mbuf_pool);

    if (ret < 0) {
      rte_exit(EXIT_FAILURE, "Rx queue setup failed: err=%d, port=%u\n", ret,
               port_id);
    }
  }

  // Setup TX Queue
  for (uint16_t q = 0; q < nb_tx_queues; q++) {
    const uint16_t nb_tx_desc = 1024;

    ret = rte_eth_tx_queue_setup(port_id, q, nb_tx_desc,
                                 rte_eth_dev_socket_id(port_id), NULL);

    if (ret < 0) {
      rte_exit(EXIT_FAILURE, "Tx queue setup failed: err=%d, port=%u\n", ret,
               port_id);
    }
  }

  // Start the port
  ret = rte_eth_dev_start(port_id);

  if (ret < 0) {
    rte_exit(EXIT_FAILURE, "rte_eth_dev_start: err=%d, port=%u\n", ret,
             port_id);
  }

  // Make the card listen to all traffic, not just traffic directed to its MAC
  // address.
  ret = rte_eth_promiscuous_enable(port_id);

  if (ret < 0) {
    rte_exit(EXIT_FAILURE, "rte_eth_promiscuous_enable: err=%d, port=%u\n", ret,
             port_id);
  }
}

static int setup_workers(worker_t** workers, struct rte_ring** worker_rings,
                         uint16_t* num_workers, flow_table_t* table,
                         spi_rule_engine_t* rule_engine, uint16_t port_id) {
  unsigned int lcore_id;
  uint16_t worker_idx = 0;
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

static void print_telemetry(const dispatcher_stats_t* disp_stats,
                            worker_t** workers, uint16_t num_workers,
                            flow_table_t* table,
                            spi_rule_engine_t* rule_engine) {
  printf("\n=================== SYSTEM TELEMETRY ===================\n");
  printf("Dispatcher Stats:\n");
  printf("  Routed Packets:               %" PRIu64 "\n",
         disp_stats->routed_packets);
  printf("  Ring Full Dropped Packets:    %" PRIu64 "\n",
         disp_stats->ring_full_dropped_packets);
  printf("--------------------------------------------------------\n");

  for (uint16_t i = 0; i < num_workers; i++) {
    worker_stats_t stats;
    worker_get_stats(workers[i], &stats);
    printf("Worker %u (lcore %u) Stats:\n", i, workers[i]->lcore_id);
    printf("  Received Packets:             %" PRIu64 "\n",
           stats.received_packets);
    printf("  Forwarded Packets:            %" PRIu64 "\n",
           stats.forwarded_packets);
    printf("  Rule Dropped Packets:         %" PRIu64 "\n",
           stats.rule_dropped_packets);
    printf("  TX Queue Dropped Packets:     %" PRIu64 "\n",
           stats.tx_queue_dropped_packets);
    printf("  Total Bytes:                  %" PRIu64 "\n", stats.total_bytes);
    printf("  Traffic Protocol Counts:\n");
    printf("    HTTP:                       %" PRIu64 "\n",
           stats.traffic[TRAFFIC_HTTP]);
    printf("    HTTPS:                      %" PRIu64 "\n",
           stats.traffic[TRAFFIC_HTTPS]);
    printf("    DNS:                        %" PRIu64 "\n",
           stats.traffic[TRAFFIC_DNS]);
    printf("    TCP:                        %" PRIu64 "\n",
           stats.traffic[TRAFFIC_TCP]);
    printf("    UDP:                        %" PRIu64 "\n",
           stats.traffic[TRAFFIC_UDP]);
    printf("    OTHER:                      %" PRIu64 "\n",
           stats.traffic[TRAFFIC_OTHER]);
    printf("--------------------------------------------------------\n");
  }

  flow_table_stats_t ft_stats;
  if (flow_table_get_stats(table, &ft_stats) == 0) {
    printf("Flow Table Stats:\n");
    printf("  Active Flows:                 %" PRIu64 "\n",
           ft_stats.active_flows);
    printf("  Created Flows:                %" PRIu64 "\n",
           ft_stats.created_flows);
    printf("  Deleted Flows:                %" PRIu64 "\n",
           ft_stats.deleted_flows);
    printf("  Timeout Flows:                %" PRIu64 "\n",
           ft_stats.timeout_flows);
  }

  if (rule_engine != NULL) {
    printf("--------------------------------------------------------\n");
    printf("SPI Rules Stats:\n");
    spi_ruleset_t* active = atomic_load_explicit(&rule_engine->active_ruleset,
                                                 memory_order_acquire);
    if (active != NULL) {
      for (uint32_t i = 0; i < active->num_rules; i++) {
        spi_rule_t* r = &active->rules[i];
        uint64_t hits =
            atomic_load_explicit(&r->hit_count, memory_order_relaxed);
        printf("  Rule [%s]: Hits = %" PRIu64 "\n", r->name, hits);
      }
    }
  }

  printf("========================================================\n");
}

static void clean_resources(worker_t** workers, uint16_t num_workers,
                            flow_table_t* table, spi_rule_engine_t* rule_engine,
                            struct rte_mempool* mbuf_pool, uint16_t port_id) {
  // Stop and close the ethernet port first before freeing memory pools
  (void)rte_eth_dev_stop(port_id);
  (void)rte_eth_dev_close(port_id);

  for (uint16_t i = 0; i < num_workers; i++) {
    if (workers[i] != NULL) {
      worker_free(workers[i]);
    }
  }
  if (table != NULL) {
    flow_table_free(table);
  }
  if (rule_engine != NULL) {
    spi_rule_engine_free(rule_engine);
  }

  if (mbuf_pool != NULL) {
    rte_mempool_free(mbuf_pool);
  }
}

int main(int argc, char** argv) {
  int ret = rte_eal_init(argc, argv);

  if (ret < 0) {
    rte_exit(EXIT_FAILURE, "Invalid EAL arguments\n");
  }

  // Move our arguments forward so it will become the app args now.
  argc -= ret;
  argv += ret;

  uint16_t nb_ports = rte_eth_dev_count_avail();

  if (nb_ports == 0) {
    rte_exit(EXIT_FAILURE, "No Ethernet ports found\n");
  }

  uint16_t port_id = 0;
  if (nb_ports > 1) {
    printf("warn: %u ports detected, but we only use one: port %u", nb_ports,
           port_id);
  }

  const uint32_t POOL_SIZE = 16384;
  const uint32_t CACHE_SIZE = 128;
  struct rte_mempool* mbuf_pool =
      rte_pktmbuf_pool_create("mbuf_pool", POOL_SIZE, CACHE_SIZE, 0,
                              RTE_MBUF_DEFAULT_BUF_SIZE, (int)rte_socket_id());

  if (mbuf_pool == NULL) {
    rte_exit(EXIT_FAILURE, "Cannot init mbuf pool\n");
  }

  init_port(port_id, mbuf_pool);

  app_args_t app_args;
  if (parse_app_args(argc, argv, &app_args) < 0) {
    (void)rte_eth_dev_stop(port_id);
    (void)rte_eth_dev_close(port_id);
    rte_mempool_free(mbuf_pool);
    rte_exit(EXIT_FAILURE, "Invalid application arguments\n");
  }

  force_quit = 0;
  (void)signal(SIGINT, handle_signal);
  (void)signal(SIGTERM, handle_signal);

  int socket_id = (int)rte_socket_id();

  flow_table_t* table =
      flow_table_new(socket_id, app_args.flow_timeout_seconds);
  if (table == NULL) {
    rte_mempool_free(mbuf_pool);
    rte_exit(EXIT_FAILURE, "Flow table creation failed\n");
  }

  spi_rule_engine_t* rule_engine = spi_rule_engine_new();
  if (rule_engine == NULL) {
    flow_table_free(table);
    rte_mempool_free(mbuf_pool);
    rte_exit(EXIT_FAILURE, "Rule engine creation failed\n");
  }

  if (spi_rule_engine_load_rules(rule_engine, "rules.cfg") < 0) {
    printf(
        "Warning: Cannot load rules.cfg. SPI filtering will be bypass-only.\n");
  } else {
    printf("Loaded SPI rules from rules.cfg successfully.\n");
  }

  worker_t* workers[MAX_WORKERS] = {NULL};
  struct rte_ring* worker_rings[MAX_WORKERS] = {NULL};

  if (setup_workers(workers, worker_rings, &app_args.num_workers, table,
                    rule_engine, port_id) < 0) {
    clean_resources(workers, app_args.num_workers, table, rule_engine,
                    mbuf_pool, port_id);
    rte_exit(EXIT_FAILURE, "Worker initialization failed\n");
  }

  for (uint16_t i = 0; i < app_args.num_workers; i++) {
    rte_eal_remote_launch(worker_process_loop, workers[i],
                          workers[i]->lcore_id);
    printf("Worker %u launched on lcore %u\n", i, workers[i]->lcore_id);
  }

  unsigned int dispatcher_rcu_thread_id = app_args.num_workers;
  dispatcher_t* dispatcher =
      dispatcher_new(table, worker_rings, app_args.num_workers, port_id,
                     socket_id, dispatcher_rcu_thread_id);

  if (dispatcher == NULL) {
    clean_resources(workers, app_args.num_workers, table, rule_engine,
                    mbuf_pool, port_id);
    rte_exit(EXIT_FAILURE, "Dispatcher initialization failed\n");
  }

  // Start flow aging thread
  if (aging_thread_start(table) != 0) {
    dispatcher_free(dispatcher);
    clean_resources(workers, app_args.num_workers, table, rule_engine,
                    mbuf_pool, port_id);
    rte_exit(EXIT_FAILURE, "Cannot create aging thread\n");
  }

  printf("Dispatcher running on Main Core %u. Press Ctrl+C to exit...\n",
         rte_get_main_lcore());

  dispatcher_loop(dispatcher, &force_quit);

  // Stop flow aging thread
  aging_thread_stop();

  printf("\nShutting down workers...\n");
  for (uint16_t i = 0; i < app_args.num_workers; i++) {
    atomic_store_explicit(&workers[i]->should_stop, true, memory_order_relaxed);
  }

  rte_eal_mp_wait_lcore();

  print_telemetry(&dispatcher->stats, workers, app_args.num_workers, table,
                  rule_engine);
  dispatcher_free(dispatcher);
  clean_resources(workers, app_args.num_workers, table, rule_engine, mbuf_pool,
                  port_id);
  rte_eal_cleanup();

  printf("Application exited gracefully.\n");
  return 0;
}
