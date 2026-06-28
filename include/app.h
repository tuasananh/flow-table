#ifndef APP_H
#define APP_H

#include <rte_mempool.h>
#include <rte_ring_core.h>
#include <stdint.h>

#include "app_args.h"
#include "common.h"
#include "dispatcher.h"
#include "flow_table.h"
#include "spi_rules.h"
#include "worker.h"

/**
 * @struct app
 * @brief Context structure managing the lifecycle of all FlowTable runtime
 * components.
 */
typedef struct {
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
} app_t;

/**
 * @brief Allocate, configure, and initialize the application context.
 *
 * Internally sets up the mempool, port configurations, flow table, SPI rules
 * engine, worker groups, and the dispatcher. If any initialization step fails,
 * it automatically frees all previously allocated sub-components.
 *
 * @param args Pointer to parsed application arguments.
 * @param port_id Ethernet port ID to configure.
 * @return Pointer to the allocated app context, or NULL on setup failure.
 */
app_t* app_create(const app_args_t* args, uint16_t port_id);

/**
 * @brief Launch workers and background control threads.
 *
 * Starts the flow aging thread and launches remote worker threads via EAL.
 *
 * @param app Pointer to the application context.
 * @param num_workers Number of workers to launch.
 * @return 0 on success, negative error code on failure.
 */
int app_start(app_t* app, uint16_t num_workers);

/**
 * @brief Signals workers to exit, waits for them, and stops control threads.
 *
 * Stops the flow aging thread, triggers workers termination flags, and waits
 * for workers to complete execution.
 *
 * @param app Pointer to the application context.
 * @param num_workers Number of workers in the group.
 */
void app_stop(app_t* app, uint16_t num_workers);

/**
 * @brief Free all EAL resources of the application context in safe order.
 *
 * Closes the ethernet port and frees heap allocations (dispatcher, flow table,
 * rule engine, workers, mempool).
 *
 * @param app Pointer to the application context.
 * @param num_workers Number of workers to free.
 */
void app_free(app_t* app, uint16_t num_workers);

#endif /* APP_H */
