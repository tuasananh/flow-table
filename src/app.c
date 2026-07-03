#include "app.h"

#include <getopt.h>
#include <inttypes.h>
#include <rte_build_config.h>
#include <rte_common.h>
#include <rte_ethdev.h>
#include <rte_ether.h>
#include <rte_launch.h>
#include <rte_lcore.h>
#include <rte_log.h>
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
#include <string.h>

#include "aging.h"
#include "common.h"
#include "dispatcher.h"
#include "flow_table.h"
#include "spi_rules.h"
#include "tui.h"
#include "worker.h"

typedef struct {
  uint16_t num_workers;
  uint64_t flow_timeout_seconds;
  char rules_filepath[MAX_FILE_NAME_LENGTH + 1];
  char log_filepath[MAX_FILE_NAME_LENGTH + 1];
  bool log_to_file;
  bool headless;
} app_args_t;

static void print_usage(const char* prgname) {
  printf(
      "%s [EAL options] -- [-w <num>] [-t <sec>] [-r <path>] [-g "
      "<path>|--log-file <path>] [--headless|--no-tui]\n"
      "  -w <num>: Number of worker threads to spawn (default %d)\n"
      "  -t <sec>: Flow inactivity timeout in seconds (default %d)\n"
      "  -r <path>: Path to SPI rules configuration file (default %s)\n"
      "  -g <path>|--log-file <path>: Redirect DPDK logs to this file (default "
      "%s in TUI, stderr in headless)\n"
      "  --headless|--no-tui: Run in headless mode without Terminal UI\n",
      prgname, DEFAULT_WORKERS, DEFAULT_TIMEOUT_SEC, DEFAULT_RULES_FILE,
      DEFAULT_LOG_FILE);
}

static int app_parse_args(int argc, char** argv, app_args_t* out_args) {
  const int decimal_base = 10;
  out_args->num_workers = DEFAULT_WORKERS;
  out_args->flow_timeout_seconds = DEFAULT_TIMEOUT_SEC;
  (void)snprintf(out_args->rules_filepath, sizeof(out_args->rules_filepath),
                 "%s", DEFAULT_RULES_FILE);
  (void)snprintf(out_args->log_filepath, sizeof(out_args->log_filepath), "%s",
                 DEFAULT_LOG_FILE);
  out_args->log_to_file = false;
  out_args->headless = false;

  static const struct option long_options[] = {
      {"workers", required_argument, 0, 'w'},
      {"timeout", required_argument, 0, 't'},
      {"rules", required_argument, 0, 'r'},
      {"log-file", required_argument, 0, 'g'},
      {"headless", no_argument, 0, 'h'},
      {"no-tui", no_argument, 0, 'n'},
      {0, 0, 0, 0}};

  int opt;
  int option_index = 0;
  // Reset getopt internal state to allow safe parsing/multiple runs
  optind = 1;

  // NOLINTNEXTLINE(concurrency-mt-unsafe)
  while ((opt = getopt_long(argc, argv, "w:t:r:g:", long_options,
                            &option_index)) != -1) {
    switch (opt) {
      case 'w': {
        char* endptr;
        long val = strtol(optarg, &endptr, decimal_base);
        if (*endptr != '\0' || val < 1 || val > MAX_WORKERS) {
          (void)fprintf(stderr, "Error: workers must be between 1 and %d\n",
                        MAX_WORKERS);
          return -1;
        }
        out_args->num_workers = (uint16_t)val;
        break;
      }
      case 't': {
        char* endptr;
        long val = strtol(optarg, &endptr, decimal_base);
        if (*endptr != '\0' || val < 1 || val > MAX_TIMEOUT_SEC) {
          (void)fprintf(stderr,
                        "Error: timeout must be between 1 and %d seconds\n",
                        MAX_TIMEOUT_SEC);
          return -1;
        }
        out_args->flow_timeout_seconds = (uint64_t)val;
        break;
      }
      case 'r': {
        size_t len = strlen(optarg);
        if (len > MAX_FILE_NAME_LENGTH) {
          (void)fprintf(stderr,
                        "Error: rules file path length (%zu) exceeds maximum "
                        "allowed (%d)\n",
                        len, MAX_FILE_NAME_LENGTH);
          return -1;
        }
        (void)snprintf(out_args->rules_filepath,
                       sizeof(out_args->rules_filepath), "%s", optarg);
        break;
      }
      case 'g': {
        size_t len = strlen(optarg);
        if (len >= sizeof(out_args->log_filepath)) {
          (void)fprintf(stderr,
                        "Error: log file path length (%zu) exceeds maximum "
                        "allowed (%zu)\n",
                        len, sizeof(out_args->log_filepath) - 1);
          return -1;
        }
        (void)snprintf(out_args->log_filepath, sizeof(out_args->log_filepath),
                       "%s", optarg);
        out_args->log_to_file = true;
        break;
      }
      case 'h':
      case 'n':
        out_args->headless = true;
        break;
      default:
        print_usage(argv[0]);
        return -1;
    }
  }

  // Ensure there are no unexpected positional arguments
  if (optind < argc) {
    (void)fprintf(stderr, "Error: Unexpected positional argument: %s\n",
                  argv[optind]);
    print_usage(argv[0]);
    return -1;
  }

  return 0;
}

struct app {
  /** App arguments */
  app_args_t args;
  /** Assigned Ethernet port ID */
  uint16_t port_id;
  /** Global mbuf packet pool */
  struct rte_mempool* mbuf_pool;
  /** Active packet flow table context */
  flow_table_t* flow_table;
  /** Shallow Packet Inspection rule engine context */
  spi_rule_engine_t* rule_engine;
  /** Array of active worker contexts */
  worker_t* workers[MAX_WORKERS];
  /** Array of packet rings assigned to each worker */
  struct rte_ring* worker_rings[MAX_WORKERS];
  /** Active packet dispatcher context */
  dispatcher_t* dispatcher;
  /** ncurses TUI context (NULL if TUI failed to start) */
  tui_t* tui;
  /** Pointer to the global atomic shutdown flag owned by main */
  volatile _Atomic sig_atomic_t* force_quit;
  /** File pointer for log redirection in headless mode */
  FILE* headless_log_file;
};

static int local_init_port(uint16_t port_id, struct rte_mempool* mbuf_pool) {
  struct rte_eth_conf port_conf = {
      .rxmode = {.max_lro_pkt_size = RTE_ETHER_MAX_LEN}};

  const uint16_t nb_rx_queues = 1;
  const uint16_t nb_tx_queues = 1;

  int ret =
      rte_eth_dev_configure(port_id, nb_rx_queues, nb_tx_queues, &port_conf);
  if (ret != 0) {
    return ret;
  }

  for (uint16_t q = 0; q < nb_rx_queues; q++) {
    const uint16_t nb_rx_desc = 1024;
    ret =
        rte_eth_rx_queue_setup(port_id, q, nb_rx_desc,
                               rte_eth_dev_socket_id(port_id), NULL, mbuf_pool);
    if (ret < 0) {
      return ret;
    }
  }

  for (uint16_t q = 0; q < nb_tx_queues; q++) {
    const uint16_t nb_tx_desc = 1024;
    ret = rte_eth_tx_queue_setup(port_id, q, nb_tx_desc,
                                 rte_eth_dev_socket_id(port_id), NULL);
    if (ret < 0) {
      return ret;
    }
  }

  ret = rte_eth_dev_start(port_id);
  if (ret < 0) {
    return ret;
  }

  ret = rte_eth_promiscuous_enable(port_id);
  if (ret < 0) {
    return ret;
  }

  return 0;
}

app_t* app_create(int argc, char** argv,
                  volatile _Atomic sig_atomic_t* force_quit) {
  app_args_t args;
  if (app_parse_args(argc, argv, &args) < 0) {
    return NULL;
  }

  uint16_t nb_ports = rte_eth_dev_count_avail();

  if (nb_ports == 0) {
    rte_exit(EXIT_FAILURE, "No Ethernet ports found\n");
  }

  int socket_id = (int)rte_socket_id();

  const uint32_t POOL_SIZE = 262144;
  const uint32_t CACHE_SIZE = 128;
  struct rte_mempool* mbuf_pool =
      rte_pktmbuf_pool_create("mbuf_pool", POOL_SIZE, CACHE_SIZE, 0,
                              RTE_MBUF_DEFAULT_BUF_SIZE, socket_id);

  if (mbuf_pool == NULL) {
    rte_exit(EXIT_FAILURE, "Failed to allocate mbuf pool\n");
  }

  uint16_t port_id = 0;

  if (local_init_port(port_id, mbuf_pool) < 0) {
    rte_mempool_free(mbuf_pool);
    rte_exit(EXIT_FAILURE, "Failed to init port\n");
  }

  flow_table_t* flow_table =
      flow_table_new(socket_id, args.flow_timeout_seconds);
  if (flow_table == NULL) {
    rte_mempool_free(mbuf_pool);
    rte_exit(EXIT_FAILURE, "Failed to init flow table\n");
  }

  spi_rule_engine_t* rule_engine = spi_rule_engine_new();
  if (rule_engine == NULL) {
    flow_table_free(flow_table);
    rte_mempool_free(mbuf_pool);
    rte_exit(EXIT_FAILURE, "Failed to init rule engine\n");
  }

  app_t* app =
      rte_zmalloc_socket("app", sizeof(app_t), RTE_CACHE_LINE_SIZE, socket_id);
  if (app == NULL) {
    spi_rule_engine_free(rule_engine);
    flow_table_free(flow_table);
    rte_mempool_free(mbuf_pool);
    rte_exit(EXIT_FAILURE, "Cannot allocate app.\n");
  }

  app->args = args;
  app->port_id = port_id;
  app->force_quit = force_quit;
  app->mbuf_pool = mbuf_pool;
  app->flow_table = flow_table;
  app->rule_engine = rule_engine;

  if (spi_rule_engine_load_rules(app->rule_engine, app->args.rules_filepath) <
      0) {
    printf("Warning: Cannot load %s. SPI filtering will be bypass-only.\n",
           app->args.rules_filepath);
  } else {
    printf("Loaded SPI rules from %s successfully.\n",
           app->args.rules_filepath);
  }

  {
    unsigned int lcore_id;
    uint16_t worker_idx = 0;
    bool init_failed = false;

    RTE_LCORE_FOREACH_WORKER(lcore_id) {
      if (worker_idx >= app->args.num_workers) {
        break;
      }

      app->workers[worker_idx] =
          worker_new(worker_idx, lcore_id, app->flow_table, rule_engine,
                     RING_SIZE, port_id);
      if (app->workers[worker_idx] == NULL) {
        (void)fprintf(stderr,
                      "Error: Cannot create worker context for index %u\n",
                      worker_idx);
        init_failed = true;
        break;
      }
      app->worker_rings[worker_idx] = app->workers[worker_idx]->rx_ring;
      worker_idx++;
    }

    if (worker_idx < app->args.num_workers) {
      if (init_failed) {
        printf(
            "Warning: Requested %u workers but only %u were initialized "
            "successfully. Adjusting to %u workers.\n",
            app->args.num_workers, worker_idx, worker_idx);
      } else {
        printf(
            "Warning: Requested %u workers but only %u worker cores are "
            "available. Adjusting to %u workers.\n",
            app->args.num_workers, worker_idx, worker_idx);
      }
      app->args.num_workers = worker_idx;
    }

    if (app->args.num_workers == 0) {
      (void)fprintf(stderr,
                    "No worker cores available. Specify more cores using -l "
                    "option.\n");
      rte_free(app);
      spi_rule_engine_free(rule_engine);
      flow_table_free(flow_table);
      rte_mempool_free(mbuf_pool);
      rte_exit(EXIT_FAILURE, "Failed to init workers");
    }
  }

  unsigned int dispatcher_rcu_thread_id = app->args.num_workers;
  app->dispatcher =
      dispatcher_new(app->flow_table, app->worker_rings, app->args.num_workers,
                     app->port_id, socket_id, dispatcher_rcu_thread_id);
  if (app->dispatcher == NULL) {
    for (uint16_t i = 0; i < app->args.num_workers; i++) {
      worker_free(app->workers[i]);
    }
    rte_free(app);
    spi_rule_engine_free(rule_engine);
    flow_table_free(flow_table);
    rte_mempool_free(mbuf_pool);
    rte_exit(EXIT_FAILURE, "Failed to init dispatcher\n");
  }

  if (app->args.headless) {
    app->tui = NULL;
    if (app->args.log_to_file) {
      app->headless_log_file = fopen(app->args.log_filepath, "a+");
      if (app->headless_log_file != NULL) {
        rte_openlog_stream(app->headless_log_file);
      } else {
        (void)fprintf(stderr,
                      "Warning: Cannot open log file %s. Logging to stderr.\n",
                      app->args.log_filepath);
      }
    }
  } else {
    app->tui = tui_new(app, app->force_quit);
    if (app->tui == NULL) {
      printf("Warning: TUI initialization failed. Running in headless mode.\n");
    }
  }

  return app;
}

int app_run(app_t* app) {
  if (app == NULL) {
    return -EINVAL;
  }

  for (uint16_t i = 0; i < app->args.num_workers; i++) {
    int ret = rte_eal_remote_launch(worker_process_loop, app->workers[i],
                                    app->workers[i]->lcore_id);
    if (ret < 0) {
      return ret;
    }
    printf("Worker %u launched on lcore %u\n", i, app->workers[i]->lcore_id);
  }

  if (aging_thread_start(app->flow_table) != 0) {
    return -EFAULT;
  }

  if (app->tui != NULL) {
    if (tui_run(app->tui) != 0) {
      printf("Warning: TUI start failed. Running in headless mode.\n");
    }
  }

  // Block until force_quit is set
  dispatcher_loop(app->dispatcher, app->force_quit);

  // Shutdown sequence
  if (app->tui != NULL) {
    tui_stop(app->tui);
  }

  aging_thread_stop();

  printf("\nShutting down workers...\n");
  for (uint16_t i = 0; i < app->args.num_workers; i++) {
    atomic_store_explicit(&app->workers[i]->should_stop, true,
                          memory_order_relaxed);
  }
  rte_eal_mp_wait_lcore();

  return 0;
}

void app_free(app_t* app) {
  if (app == NULL) {
    return;
  }

  (void)rte_eth_dev_stop(app->port_id);
  (void)rte_eth_dev_close(app->port_id);

  dispatcher_free(app->dispatcher);

  for (uint16_t i = 0; i < app->args.num_workers; i++) {
    worker_free(app->workers[i]);
  }
  flow_table_free(app->flow_table);
  spi_rule_engine_free(app->rule_engine);
  tui_free(app->tui);

  unsigned int avail = rte_mempool_avail_count(app->mbuf_pool);
  printf("Mempool availability on exit: %u / %u (in-use: %u)\n", avail,
         app->mbuf_pool->size, app->mbuf_pool->size - avail);
  rte_mempool_free(app->mbuf_pool);

  if (app->headless_log_file != NULL) {
    rte_openlog_stream(NULL);
    (void)fclose(app->headless_log_file);
    app->headless_log_file = NULL;
  }

  printf("\n--- DPDK Heap Stats on Exit ---\n");
  rte_malloc_dump_stats(stdout, NULL);
  printf("--------------------------------\n");

  rte_free(app);
}

void app_print_telemetry(app_t* app) {
  if (app == NULL) {
    return;
  }

  app_telemetry_t telemetry;
  app_get_telemetry(app, &telemetry);

  printf("\n=================== SYSTEM TELEMETRY ===================\n");
  printf("Dispatcher Stats:\n");
  printf("  Received Packets:             %" PRIu64 "\n",
         telemetry.dispatcher_received_packets);
  printf("  Routed Packets:               %" PRIu64 "\n",
         telemetry.dispatcher_routed_packets);
  printf("  Ring Full Dropped Packets:    %" PRIu64 "\n",
         telemetry.dispatcher_ring_dropped);
  printf("--------------------------------------------------------\n");

  for (uint16_t i = 0; i < telemetry.num_workers; i++) {
    const worker_stats_t* stats = &telemetry.workers[i].stats;
    printf("Worker %u (lcore %u) Stats:\n", i, telemetry.workers[i].lcore_id);
    printf("  Received Packets:             %" PRIu64 "\n",
           stats->received_packets);
    printf("  Forwarded Packets:            %" PRIu64 "\n",
           stats->forwarded_packets);
    printf("  Rule Dropped Packets:         %" PRIu64 "\n",
           stats->rule_dropped_packets);
    printf("  TX Queue Dropped Packets:     %" PRIu64 "\n",
           stats->tx_queue_dropped_packets);
    printf("  Ring Dropped Packets:         %" PRIu64 "\n",
           telemetry.workers[i].ring_dropped_packets);
    printf("  Total Bytes:                  %" PRIu64 "\n", stats->total_bytes);
    printf("  Traffic Protocol Counts:\n");
    printf("    HTTP:                       %" PRIu64 "\n",
           stats->traffic[TRAFFIC_HTTP]);
    printf("    HTTPS:                      %" PRIu64 "\n",
           stats->traffic[TRAFFIC_HTTPS]);
    printf("    DNS:                        %" PRIu64 "\n",
           stats->traffic[TRAFFIC_DNS]);
    printf("    TCP:                        %" PRIu64 "\n",
           stats->traffic[TRAFFIC_TCP]);
    printf("    UDP:                        %" PRIu64 "\n",
           stats->traffic[TRAFFIC_UDP]);
    printf("    OTHER:                      %" PRIu64 "\n",
           stats->traffic[TRAFFIC_OTHER]);
    printf("--------------------------------------------------------\n");
  }

  if (telemetry.flow_table_stats_valid) {
    printf("Flow Table Stats:\n");
    printf("  Active Flows:                 %" PRIu64 "\n",
           telemetry.flow_table_stats.active_flows);
    printf("  Created Flows:                %" PRIu64 "\n",
           telemetry.flow_table_stats.created_flows);
    printf("  Deleted Flows:                %" PRIu64 "\n",
           telemetry.flow_table_stats.deleted_flows);
    printf("  Timeout Flows:                %" PRIu64 "\n",
           telemetry.flow_table_stats.timeout_flows);
  }

  if (telemetry.rule_engine != NULL) {
    printf("--------------------------------------------------------\n");
    printf("SPI Rules Stats:\n");
    spi_ruleset_t* active = atomic_load_explicit(
        &telemetry.rule_engine->active_ruleset, memory_order_acquire);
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

void app_get_telemetry(const app_t* app, app_telemetry_t* telemetry) {
  if (app == NULL || telemetry == NULL) {
    return;
  }
  memset(telemetry, 0, sizeof(app_telemetry_t));

  uint16_t num_workers = app->dispatcher ? app->dispatcher->num_workers : 0;
  telemetry->num_workers = num_workers;
  telemetry->rule_engine = app->rule_engine;

  for (uint16_t i = 0; i < num_workers; i++) {
    if (app->workers[i] != NULL) {
      worker_stats_t w_stats;
      worker_get_stats(app->workers[i], &w_stats);

      telemetry->total_tx_packets += w_stats.forwarded_packets;
      telemetry->total_rule_dropped += w_stats.rule_dropped_packets;
      telemetry->total_tx_dropped += w_stats.tx_queue_dropped_packets;
      telemetry->total_bytes += w_stats.total_bytes;

      telemetry->workers[i].worker_id = app->workers[i]->worker_id;
      telemetry->workers[i].lcore_id = app->workers[i]->lcore_id;
      telemetry->workers[i].stats = w_stats;
      telemetry->workers[i].ring_dropped_packets =
          app->dispatcher
              ? app->dispatcher->stats.worker_ring_dropped_packets[i]
              : 0;
    }
  }

  if (app->dispatcher != NULL) {
    telemetry->dispatcher_received_packets =
        app->dispatcher->stats.received_packets;
    telemetry->dispatcher_ring_dropped =
        app->dispatcher->stats.ring_full_dropped_packets;
    telemetry->dispatcher_routed_packets =
        app->dispatcher->stats.routed_packets;
    // Set total_rx_packets to dispatcher received_packets so the global RX
    // count represents absolute link ingress packets.
    telemetry->total_rx_packets = telemetry->dispatcher_received_packets;
  }

  if (app->flow_table != NULL) {
    flow_table_stats_t ft_stats;
    if (flow_table_get_stats(app->flow_table, &ft_stats) == 0) {
      telemetry->flow_table_stats = ft_stats;
      telemetry->flow_table_stats_valid = true;
    }
  }
}

void app_reset_stats(app_t* app) {
  if (app == NULL) {
    return;
  }

  uint16_t num_workers = app->dispatcher ? app->dispatcher->num_workers : 0;
  for (uint16_t i = 0; i < num_workers; i++) {
    if (app->workers[i] != NULL) {
      worker_clear_stats(app->workers[i]);
    }
  }

  if (app->dispatcher != NULL) {
    dispatcher_clear_stats(app->dispatcher);
  }
}

int app_reload_rules(app_t* app, const char* filepath) {
  if (app == NULL || app->rule_engine == NULL || filepath == NULL) {
    return -EINVAL;
  }
  return spi_rule_engine_reload(app->rule_engine, filepath);
}

const char* app_get_rules_filepath(const app_t* app) {
  if (app == NULL) {
    return NULL;
  }
  return app->args.rules_filepath;
}

const char* app_get_log_filepath(const app_t* app) {
  if (app == NULL) {
    return NULL;
  }
  return app->args.log_filepath;
}

bool app_is_log_to_file(const app_t* app) {
  if (app == NULL) {
    return false;
  }
  return app->args.log_to_file;
}

bool app_is_headless(const app_t* app) {
  if (app == NULL) {
    return false;
  }
  return app->args.headless;
}
