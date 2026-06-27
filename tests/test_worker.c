#include <assert.h>
#include <rte_eal.h>
#include <rte_ether.h>
#include <rte_ip4.h>
#include <rte_lcore.h>
#include <rte_mbuf.h>
#include <rte_memory.h>
#include <rte_mempool.h>
#include <stdatomic.h>
#include <stdio.h>

#include "flow_table.h"
#include "test_common.h"
#include "worker.h"

static void verify_worker_properties(const worker_t* worker,
                                     unsigned int expected_lcore,
                                     const flow_table_t* expected_table) {
  assert(worker != NULL);
  assert(worker->worker_id == 0);
  assert(worker->lcore_id == expected_lcore);
  assert(worker->flow_table == expected_table);
  assert(atomic_load_explicit(&worker->should_stop, memory_order_relaxed) ==
         false);
  assert(worker->tx_port_id == 0);
  assert(worker->rx_ring != NULL);
}

static void verify_worker_initial_stats(const worker_t* worker) {
  worker_stats_t stats;
  worker_get_stats(worker, &stats);
  assert(stats.received_packets == 0);
  assert(stats.forwarded_packets == 0);
  assert(stats.rule_dropped_packets == 0);
  assert(stats.ring_full_dropped_packets == 0);
  assert(stats.tx_queue_dropped_packets == 0);
  assert(stats.total_bytes == 0);
}

static void test_worker_lifecycle(void) {
  flow_table_t* table = flow_table_new(SOCKET_ID_ANY);
  assert(table != NULL);

  // Create a worker on lcore 0 (or next lcore if available)
  unsigned int lcore_id = rte_lcore_id();
  const unsigned int RING_SIZE = 1024;
  worker_t* worker = worker_new(0, lcore_id, table, RING_SIZE, 0);

  verify_worker_properties(worker, lcore_id, table);
  verify_worker_initial_stats(worker);

  // Clear stats
  worker_clear_stats(worker);

  worker_free(worker);
  flow_table_free(table);
  PASS();
}

int main(void) {
  char* eal_args[] = {
      "test_worker",
      "-l",
      "0",
      "--no-huge",
      "-m",
      "1024",
      "--vdev=net_pcap0,rx_pcap=test_sanity.pcap,tx_pcap=/dev/null",
      NULL};

  const int eal_argc = 7;
  int ret = rte_eal_init(eal_argc, eal_args);
  if (ret < 0) {
    (void)fprintf(stderr, "Failed to initialize EAL\n");
    return 1;
  }

  printf("Running worker tests...\n\n");
  test_worker_lifecycle();
  printf("\nAll worker tests PASSED!\n");

  rte_eal_cleanup();
  return 0;
}
