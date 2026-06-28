#include "telemetry.h"

#include <inttypes.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>

#include "dispatcher.h"
#include "flow_table.h"
#include "spi_rules.h"
#include "worker.h"

void print_telemetry(const dispatcher_stats_t* disp_stats, worker_t** workers,
                     uint16_t num_workers, flow_table_t* table,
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
