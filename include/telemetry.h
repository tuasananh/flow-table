#ifndef TELEMETRY_H
#define TELEMETRY_H

#include <stdint.h>

#include "dispatcher.h"
#include "flow_table.h"
#include "spi_rules.h"
#include "worker.h"

/**
 * @brief Prints real-time system metrics and statistics.
 *
 * Formats and prints telemetry for the dispatcher, individual worker lcores
 * (including protocols counts), active flow counts, and SPI rules hit metrics.
 *
 * @param disp_stats Pointer to the dispatcher statistics.
 * @param workers Array of worker contexts.
 * @param num_workers Number of workers in the system.
 * @param table Pointer to the flow table.
 * @param rule_engine Pointer to the shallow packet inspection rule engine.
 */
void print_telemetry(const dispatcher_stats_t* disp_stats, worker_t** workers,
                     uint16_t num_workers, flow_table_t* table,
                     spi_rule_engine_t* rule_engine);

#endif /* TELEMETRY_H */
