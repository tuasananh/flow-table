#ifndef APP_H
#define APP_H

#include <rte_mempool.h>
#include <rte_ring_core.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>

#include "common.h"
#include "flow_table.h"
#include "spi_rules.h"
#include "worker.h"

/**
 * @struct app
 * @brief Context structure managing the lifecycle of all FlowTable runtime
 * components.
 */
typedef struct app app_t;

/**
 * @struct app_telemetry
 * @brief Snapshot of all application metrics and topology.
 */
typedef struct {
  uint16_t num_workers;
  uint64_t total_rx_packets;
  uint64_t total_tx_packets;
  uint64_t total_rule_dropped;
  uint64_t total_tx_dropped;
  uint64_t total_bytes;
  uint64_t dispatcher_received_packets;
  uint64_t dispatcher_ring_dropped;
  uint64_t dispatcher_routed_packets;

  flow_table_stats_t flow_table_stats;
  bool flow_table_stats_valid;

  struct {
    uint8_t worker_id;
    unsigned int lcore_id;
    worker_stats_t stats;
    uint64_t ring_dropped_packets;
  } workers[MAX_WORKERS];

  spi_rule_engine_t* rule_engine;
} app_telemetry_t;

/**
 * @brief Allocate, configure, and initialize the application context.
 *
 * Parses argc/argv for application options, then sets up the mempool, port
 * configurations, flow table, SPI rules engine, worker groups, and the
 * dispatcher. If any initialization step fails, it automatically frees all
 * previously allocated sub-components and exit out of the app.
 *
 * @param argc      Argument count (after EAL arguments have been consumed).
 * @param argv      Argument vector (after EAL arguments have been consumed).
 * @param force_quit Pointer to the global atomic shutdown flag.
 * @return Pointer to the allocated app context, or NULL on setup failure.
 */
app_t* app_create(int argc, char** argv,
                  volatile _Atomic sig_atomic_t* force_quit);

/**
 * @brief Run the application for its full lifetime.
 *
 * Launches worker lcores, the flow aging thread, and the TUI thread, then
 * blocks on the dispatcher loop until force_quit is set. On return, all
 * threads have been stopped and joined — the application is ready for
 * app_free().
 *
 * @param app Pointer to the application context.
 * @return 0 on clean shutdown, negative error code on failure.
 */
int app_run(app_t* app);

/**
 * @brief Free all EAL resources of the application context in safe order.
 *
 * Closes the ethernet port and frees heap allocations (dispatcher, flow table,
 * rule engine, workers, mempool). Must be called after app_run() returns.
 *
 * @param app Pointer to the application context.
 */
void app_free(app_t* app);

void app_print_telemetry(app_t* app);

/**
 * @brief Populate a thread-safe snapshot of system-wide telemetry.
 *
 * @param app       Pointer to the application context.
 * @param telemetry Pointer to the destination telemetry structure.
 */
void app_get_telemetry(const app_t* app, app_telemetry_t* telemetry);

/**
 * @brief Reset statistics counters for workers and dispatcher.
 *
 * @param app Pointer to the application context.
 */
void app_reset_stats(app_t* app);

/**
 * @brief Thread-safe reload of the SPI rule engine configuration.
 *
 * @param app      Pointer to the application context.
 * @param filepath Path to the rule configuration file.
 * @return 0 on success, negative error code on failure.
 */
int app_reload_rules(app_t* app, const char* filepath);

/**
 * @brief Get the configured rules filepath.
 *
 * @param app Pointer to the application context.
 * @return Const pointer to the rules filepath string, or NULL if app is
 * invalid.
 */
const char* app_get_rules_filepath(const app_t* app);

/**
 * @brief Get the configured log filepath.
 *
 * @param app Pointer to the application context.
 * @return Const pointer to the log filepath string, or NULL if app is invalid.
 */
const char* app_get_log_filepath(const app_t* app);

/**
 * @brief Check if log redirection to a file is explicitly enabled.
 *
 * @param app Pointer to the application context.
 * @return True if log redirection is enabled, false otherwise.
 */
bool app_is_log_to_file(const app_t* app);

/**
 * @brief Check if the application is running in headless mode.
 *
 * @param app Pointer to the application context.
 * @return True if headless, false otherwise.
 */
bool app_is_headless(const app_t* app);

/**
 * @brief Get the configured DPDK Ethernet port ID.
 *
 * @param app Pointer to the application context.
 * @return The port ID.
 */
uint16_t app_get_port_id(const app_t* app);

/**
 * @brief Get the configured worker SPSC ring buffer size.
 *
 * @param app Pointer to the application context.
 * @return The ring size.
 */
uint32_t app_get_ring_size(const app_t* app);

#endif /* APP_H */
