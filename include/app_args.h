#ifndef APP_ARGS_H
#define APP_ARGS_H

#include <stdbool.h>
#include <stdint.h>

#include "common.h"

/**
 * @struct app_args
 * @brief Structured configuration parsed from command line options.
 */
typedef struct {
  /** Number of worker threads to spawn */
  uint16_t num_workers;
  /** Flow inactivity timeout in seconds */
  uint64_t flow_timeout_seconds;
  /** Filepath to Shallow Packet Inspection rules configuration */
  char rules_filepath[MAX_FILE_NAME_LENGTH + 1];
  /** Filepath for DPDK log output redirection */
  char log_filepath[MAX_FILE_NAME_LENGTH + 1];
  /** Flag indicating whether log path was explicitly specified */
  bool log_to_file;
  /** Flag indicating whether ncurses TUI should be bypassed */
  bool headless;
  /** Whether TUI metrics should be formatted as human-readable */
  bool human_readable;
  /** DPDK Ethernet port identifier */
  uint16_t port_id;
  /** Worker SPSC ring buffer size */
  uint32_t ring_size;
  /** Flow table capacity */
  uint32_t flow_capacity;
  /** EAL packet buffer mempool size */
  uint32_t pool_size;
  /** per-lcore mempool cache size */
  uint32_t cache_size;
  /** Tuning scan chunks for aging thread */
  uint32_t aging_chunks;
} app_args_t;

/**
 * @brief Parse application arguments using getopt_long.
 *
 * @param argc     Argument count.
 * @param argv     Argument vector.
 * @param out_args Destination arguments structure.
 * @return 0 on success, negative error code on failure.
 */
int app_parse_args(int argc, char** argv, app_args_t* out_args);

#endif /* APP_ARGS_H */
