#include "app_args.h"

#include <getopt.h>
#include <rte_build_config.h>
#include <rte_ethdev.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common.h"

static void print_usage(const char* prgname) {
  printf(
      "%s [EAL options] -- [-w <num>] [-t <sec>] [-r <path>] [-g "
      "<path>|--log-file <path>] [-n|--headless|--no-tui] "
      "[-h|--human-readable] "
      "[-p <port_id>|--port <port_id>] [--ring-size <size>] [-c "
      "<capacity>|--capacity <capacity>] "
      "[--pool-size <size>] [--cache-size <size>] [--aging-chunks <num>]\n"
      "  -w <num>: Number of worker threads to spawn (default %d)\n"
      "  -t <sec>: Flow inactivity timeout in seconds (default %d)\n"
      "  -r <path>: Path to SPI rules configuration file (default %s)\n"
      "  -g <path>|--log-file <path>: Redirect DPDK logs to this file (default "
      "%s in TUI, stderr in headless)\n"
      "  -n|--headless|--no-tui: Run in headless mode without Terminal UI\n"
      "  -h|--human-readable: Format TUI metrics to be human-readable\n"
      "  -p <port_id>|--port <port_id>: DPDK Ethernet port ID (default 0)\n"
      "  --ring-size <size>: Worker SPSC ring buffer size (power of 2, default "
      "%d)\n"
      "  -c <capacity>|--capacity <capacity>: Flow table capacity (power of 2, "
      "default %d)\n"
      "  --pool-size <size>: EAL packet buffer mempool size (default %d)\n"
      "  --cache-size <size>: Per-lcore mempool cache size (default %d)\n"
      "  --aging-chunks <num>: Tuning scan chunks for aging thread (default "
      "%d)\n",
      prgname, DEFAULT_WORKERS, DEFAULT_TIMEOUT_SEC, DEFAULT_RULES_FILE,
      DEFAULT_LOG_FILE, DEFAULT_RING_SIZE, DEFAULT_FLOW_CAPACITY,
      DEFAULT_POOL_SIZE, DEFAULT_CACHE_SIZE, DEFAULT_AGING_CHUNKS);
}

int app_parse_args(int argc, char** argv, app_args_t* out_args) {
  const int decimal_base = 10;
  out_args->num_workers = DEFAULT_WORKERS;
  out_args->flow_timeout_seconds = DEFAULT_TIMEOUT_SEC;
  (void)snprintf(out_args->rules_filepath, sizeof(out_args->rules_filepath),
                 "%s", DEFAULT_RULES_FILE);
  (void)snprintf(out_args->log_filepath, sizeof(out_args->log_filepath), "%s",
                 DEFAULT_LOG_FILE);
  out_args->log_to_file = false;
  out_args->headless = false;
  out_args->human_readable = false;
  out_args->port_id = 0;
  out_args->ring_size = DEFAULT_RING_SIZE;
  out_args->flow_capacity = DEFAULT_FLOW_CAPACITY;
  out_args->pool_size = DEFAULT_POOL_SIZE;
  out_args->cache_size = DEFAULT_CACHE_SIZE;
  out_args->aging_chunks = DEFAULT_AGING_CHUNKS;

  enum {
    RING_SIZE_VAL = 1000,
    POOL_SIZE_VAL = 1001,
    CACHE_SIZE_VAL = 1002,
    AGING_CHUNKS_VAL = 1003
  };
  static const struct option long_options[] = {
      {"workers", required_argument, 0, 'w'},
      {"timeout", required_argument, 0, 't'},
      {"rules", required_argument, 0, 'r'},
      {"log-file", required_argument, 0, 'g'},
      {"headless", no_argument, 0, 'n'},
      {"no-tui", no_argument, 0, 'n'},
      {"human-readable", no_argument, 0, 'h'},
      {"port", required_argument, 0, 'p'},
      {"ring-size", required_argument, 0, RING_SIZE_VAL},
      {"capacity", required_argument, 0, 'c'},
      {"pool-size", required_argument, 0, POOL_SIZE_VAL},
      {"cache-size", required_argument, 0, CACHE_SIZE_VAL},
      {"aging-chunks", required_argument, 0, AGING_CHUNKS_VAL},
      {0, 0, 0, 0}};

  int opt;
  int option_index = 0;
  // Reset getopt internal state to allow safe parsing/multiple runs
  optind = 1;

  // NOLINTNEXTLINE(concurrency-mt-unsafe)
  while ((opt = getopt_long(argc, argv, "w:t:r:g:p:c:hn", long_options,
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
        out_args->human_readable = true;
        break;
      case 'n':
        out_args->headless = true;
        break;
      case 'p': {
        char* endptr;
        long val = strtol(optarg, &endptr, decimal_base);
        if (*endptr != '\0' || val < 0 || val >= RTE_MAX_ETHPORTS) {
          (void)fprintf(stderr, "Error: port ID must be between 0 and %d\n",
                        RTE_MAX_ETHPORTS - 1);
          return -1;
        }
        out_args->port_id = (uint16_t)val;
        break;
      }
      case 'c': {
        char* endptr;
        long val = strtol(optarg, &endptr, decimal_base);
        if (*endptr != '\0' || val < MIN_FLOW_CAPACITY ||
            val > MAX_FLOW_CAPACITY ||
            // Not a power of 2
            (val & (val - 1)) != 0) {
          (void)fprintf(
              stderr,
              "Error: capacity must be a power of 2 between %d and %d\n",
              MIN_FLOW_CAPACITY, MAX_FLOW_CAPACITY);
          return -1;
        }
        out_args->flow_capacity = (uint32_t)val;
        break;
      }
      case RING_SIZE_VAL: {
        char* endptr;
        long val = strtol(optarg, &endptr, decimal_base);
        if (*endptr != '\0' || val < MIN_RING_SIZE || val > MAX_RING_SIZE ||
            // Not a power of 2
            (val & (val - 1)) != 0) {
          (void)fprintf(stderr,
                        "Error: ring-size must be a power of 2 between %d "
                        "and %d\n",
                        MIN_RING_SIZE, MAX_RING_SIZE);
          return -1;
        }
        out_args->ring_size = (uint32_t)val;
        break;
      }
      case POOL_SIZE_VAL: {
        char* endptr;
        long val = strtol(optarg, &endptr, decimal_base);
        if (*endptr != '\0' || val < MIN_POOL_SIZE || val > MAX_POOL_SIZE) {
          (void)fprintf(stderr, "Error: pool-size must be between %d and %d\n",
                        MIN_POOL_SIZE, MAX_POOL_SIZE);
          return -1;
        }
        out_args->pool_size = (uint32_t)val;
        break;
      }
      case CACHE_SIZE_VAL: {
        char* endptr;
        long val = strtol(optarg, &endptr, decimal_base);
        if (*endptr != '\0' || val < 0 || val > MAX_CACHE_SIZE) {
          (void)fprintf(stderr, "Error: cache-size must be between 0 and %d\n",
                        MAX_CACHE_SIZE);
          return -1;
        }
        out_args->cache_size = (uint32_t)val;
        break;
      }
      case AGING_CHUNKS_VAL: {
        char* endptr;
        long val = strtol(optarg, &endptr, decimal_base);
        if (*endptr != '\0' || val < MIN_AGING_CHUNKS ||
            val > MAX_AGING_CHUNKS) {
          (void)fprintf(stderr,
                        "Error: aging-chunks must be between %d and %d\n",
                        MIN_AGING_CHUNKS, MAX_AGING_CHUNKS);
          return -1;
        }
        out_args->aging_chunks = (uint32_t)val;
        break;
      }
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
