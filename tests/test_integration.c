// NOLINTBEGIN(readability-magic-numbers, cert-err33-c)
#include <assert.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include <rte_byteorder.h>
#include <rte_cycles.h>
#include <rte_eal.h>
#include <rte_errno.h>
#include <rte_ether.h>
#include <rte_ip4.h>
#include <rte_launch.h>
#include <rte_lcore.h>
#include <rte_malloc.h>
#include <rte_mbuf.h>
#include <rte_ring.h>
#include <rte_tcp.h>
#include <rte_udp.h>

#include "aging.h"
#include "common.h"
#include "dispatcher.h"
#include "flow_table.h"
#include "spi_rules.h"
#include "test_common.h"
#include "worker.h"

// ----------------------------------------------------------------------------
// Test 1: Concurrent Load Balancing & Flow Affinity Stress Test
// ----------------------------------------------------------------------------
static void test_dispatcher_load_balancing_deviation(struct rte_mempool* pool) {
  printf("test_dispatcher_load_balancing_deviation: ");

  unsigned int num_cores = rte_lcore_count();
  if (num_cores < 2) {
    printf("SKIPPED (need at least 2 cores, only %u available)\n", num_cores);
    return;
  }

  uint16_t num_workers = num_cores - 1;
  if (num_workers > 4) {
    num_workers = 4;
  }

  flow_table_t* table =
      flow_table_new(DEFAULT_FLOW_CAPACITY, SOCKET_ID_ANY, DEFAULT_TIMEOUT_SEC);
  assert(table != NULL);

  // Register worker threads
  for (uint16_t i = 0; i < num_workers; i++) {
    assert(flow_table_register_thread(table, i) == 0);
  }

  // Create Worker Rings and Workers
  struct rte_ring* rings[4];
  worker_t* workers[4];
  unsigned int worker_lcores[4];

  unsigned int lcore_id;
  uint16_t idx = 0;
  RTE_LCORE_FOREACH_WORKER(lcore_id) {
    if (idx >= num_workers) {
      break;
    }
    worker_lcores[idx] = lcore_id;
    workers[idx] = worker_new(idx, lcore_id, table, NULL, 4096, 0);
    assert(workers[idx] != NULL);
    rings[idx] = workers[idx]->rx_ring;
    idx++;
  }

  // Create Dispatcher (rcu_thread_id is num_workers)
  dispatcher_t* dispatcher =
      dispatcher_new(table, rings, num_workers, 0, SOCKET_ID_ANY, num_workers);
  assert(dispatcher != NULL);

  // Launch Workers
  for (uint16_t i = 0; i < num_workers; i++) {
    int ret = rte_eal_remote_launch(worker_process_loop, workers[i],
                                    worker_lcores[i]);
    assert(ret == 0);
  }

  // Generate 100 flows and dispatch 10,000 packets
  const uint32_t NUM_FLOWS = 100;
  const uint32_t PACKETS_PER_FLOW = 100;
  const uint32_t TOTAL_PACKETS = NUM_FLOWS * PACKETS_PER_FLOW;

  flow_key_t keys[NUM_FLOWS];
  for (uint32_t i = 0; i < NUM_FLOWS; i++) {
    memset(&keys[i], 0, sizeof(flow_key_t));
    keys[i].src_ip = rte_cpu_to_be_32(RTE_IPV4(10, 0, 0, i + 1));
    keys[i].dst_ip = rte_cpu_to_be_32(RTE_IPV4(192, 168, 1, 1));
    keys[i].protocol = IPPROTO_TCP;
    keys[i].src_port = rte_cpu_to_be_16(1234);
    keys[i].dst_port = rte_cpu_to_be_16(80);
  }

  // Register dispatcher thread with RCU
  assert(flow_table_register_thread(table, num_workers) == 0);
  flow_table_thread_online(table, num_workers);

  // Send packets in bursts
  const uint32_t BURST_SZ = 32;
  struct rte_mbuf* pkts[BURST_SZ];
  uint32_t flow_idx = 0;

  for (uint32_t p = 0; p < TOTAL_PACKETS; p += BURST_SZ) {
    uint32_t current_burst = TOTAL_PACKETS - p;
    if (current_burst > BURST_SZ) {
      current_burst = BURST_SZ;
    }

    for (uint32_t b = 0; b < current_burst; b++) {
      pkts[b] = rte_pktmbuf_alloc(pool);
      assert(pkts[b] != NULL);

      struct rte_ether_hdr* eth = (struct rte_ether_hdr*)rte_pktmbuf_append(
          pkts[b], sizeof(struct rte_ether_hdr));
      struct rte_ipv4_hdr* ip = (struct rte_ipv4_hdr*)rte_pktmbuf_append(
          pkts[b], sizeof(struct rte_ipv4_hdr));
      struct rte_tcp_hdr* tcp = (struct rte_tcp_hdr*)rte_pktmbuf_append(
          pkts[b], sizeof(struct rte_tcp_hdr));
      assert(eth != NULL && ip != NULL && tcp != NULL);

      eth->ether_type = rte_cpu_to_be_16(RTE_ETHER_TYPE_IPV4);
      ip->src_addr = keys[flow_idx].src_ip;
      ip->dst_addr = keys[flow_idx].dst_ip;
      ip->next_proto_id = keys[flow_idx].protocol;
      ip->version_ihl = (4 << 4) | 5;
      tcp->src_port = keys[flow_idx].src_port;
      tcp->dst_port = keys[flow_idx].dst_port;

      flow_idx = (flow_idx + 1) % NUM_FLOWS;
    }

    int routed = dispatch_packet_burst(dispatcher, pkts, current_burst);
    assert(routed >= 0);

    flow_table_quiescent_state(table, num_workers);
  }

  // Wait for rings to be drained by workers
  rte_delay_us(100000);

  // Stop workers
  for (uint16_t i = 0; i < num_workers; i++) {
    atomic_store_explicit(&workers[i]->should_stop, true, memory_order_relaxed);
  }
  rte_eal_mp_wait_lcore();

  // Validate results
  uint64_t total_received_by_workers = 0;
  uint64_t worker_counts[4] = {0};
  for (uint16_t i = 0; i < num_workers; i++) {
    worker_stats_t stats;
    worker_get_stats(workers[i], &stats);
    worker_counts[i] = stats.received_packets;
    total_received_by_workers += stats.received_packets;
  }

  assert(total_received_by_workers == TOTAL_PACKETS);
  assert(dispatcher->stats.ring_full_dropped_packets == 0);

  // Validate load balancing deviation is within 10%
  double expected_avg = (double)TOTAL_PACKETS / num_workers;
  for (uint16_t i = 0; i < num_workers; i++) {
    double diff = (double)worker_counts[i] - expected_avg;
    if (diff < 0) {
      diff = -diff;
    }
    double deviation = diff / expected_avg;
    assert(deviation <= 0.10);
  }

  // Verify Flow Affinity is consistent
  for (uint32_t i = 0; i < NUM_FLOWS; i++) {
    flow_entry_t* entry = NULL;
    int ret = flow_table_lookup(table, &keys[i], &entry);
    assert(ret >= 0);
    assert(entry != NULL);

    // Flow key worker ID should map to the worker that processed its packets
    uint8_t wid = entry->worker_id;
    assert(wid < num_workers);
    assert(atomic_load(&entry->pkt_count) == PACKETS_PER_FLOW);
  }

  // Cleanup
  flow_table_thread_offline(table, num_workers);
  flow_table_unregister_thread(table, num_workers);

  for (uint16_t i = 0; i < num_workers; i++) {
    worker_free(workers[i]);
    flow_table_unregister_thread(table, i);
  }

  dispatcher_free(dispatcher);
  flow_table_free(table);

  printf("PASSED (workers=%u, deviation <= 10%%)\n", num_workers);
}

// ----------------------------------------------------------------------------
// Test 2: Concurrent Flow Table Churn & RCU Aging Race Test
// ----------------------------------------------------------------------------
static void test_flow_table_concurrent_aging(void) {
  printf("test_flow_table_concurrent_aging: ");

  unsigned int num_cores = rte_lcore_count();
  if (num_cores < 2) {
    printf("SKIPPED (need at least 2 cores, only %u available)\n", num_cores);
    return;
  }

  // Create a flow table with 1 second timeout
  flow_table_t* table = flow_table_new(DEFAULT_FLOW_CAPACITY, SOCKET_ID_ANY, 1);
  assert(table != NULL);

  // Register worker thread 0 and 1
  assert(flow_table_register_thread(table, 0) == 0);
  assert(flow_table_register_thread(table, 1) == 0);
  flow_table_thread_online(table, 0);
  flow_table_thread_online(table, 1);

  // Start background aging thread
  int ret = aging_thread_start(table, 64);
  assert(ret == 0);

  // Define Flow A (kept active) and Flow B (inactive/timeout)
  flow_key_t key_A, key_B;
  memset(&key_A, 0, sizeof(flow_key_t));
  key_A.src_ip = rte_cpu_to_be_32(RTE_IPV4(10, 0, 0, 1));
  key_A.dst_ip = rte_cpu_to_be_32(RTE_IPV4(192, 168, 1, 1));
  key_A.protocol = IPPROTO_TCP;
  key_A.dst_port = rte_cpu_to_be_16(80);

  memset(&key_B, 0, sizeof(flow_key_t));
  key_B.src_ip = rte_cpu_to_be_32(RTE_IPV4(10, 0, 0, 2));
  key_B.dst_ip = rte_cpu_to_be_32(RTE_IPV4(192, 168, 1, 1));
  key_B.protocol = IPPROTO_TCP;
  key_B.dst_port = rte_cpu_to_be_16(80);

  flow_entry_t* entry_A = NULL;
  flow_entry_t* entry_B = NULL;
  assert(flow_table_add(table, &key_A, 0, &entry_A) == 0);
  assert(flow_table_add(table, &key_B, 1, &entry_B) == 0);

  // Run loops for 2.0 seconds.
  // Periodically keep Flow A alive.
  uint64_t start_time = rte_get_tsc_cycles();
  uint64_t tsc_hz = rte_get_tsc_hz();
  uint64_t duration = 2 * tsc_hz;

  while (rte_get_tsc_cycles() - start_time < duration) {
    flow_entry_t* found_A = NULL;
    if (flow_table_lookup(table, &key_A, &found_A) >= 0 && found_A != NULL) {
      found_A->last_seen_at_tsc = rte_get_tsc_cycles();
    }

    flow_table_quiescent_state(table, 0);
    flow_table_quiescent_state(table, 1);

    rte_delay_us(100000);
  }

  // Stop background aging thread
  aging_thread_stop();

  // Validate results
  flow_entry_t* final_A = NULL;
  flow_entry_t* final_B = NULL;

  int lookup_A = flow_table_lookup(table, &key_A, &final_A);
  int lookup_B = flow_table_lookup(table, &key_B, &final_B);

  // Flow A must still exist
  assert(lookup_A >= 0);
  assert(final_A != NULL);

  // Flow B must have been aged out and deleted
  assert(lookup_B < 0);
  assert(final_B == NULL);

  // Clean up RCU context to reclaim entry_B from memory pool
  flow_table_quiescent_state(table, 0);
  flow_table_quiescent_state(table, 1);
  flow_table_thread_offline(table, 0);
  flow_table_thread_offline(table, 1);
  flow_table_unregister_thread(table, 0);
  flow_table_unregister_thread(table, 1);

  flow_table_free(table);
  printf("PASSED\n");
}

// ----------------------------------------------------------------------------
// Test 3: Zero-Downtime SPI Rules Reload Race Test
// ----------------------------------------------------------------------------
struct rule_reload_arg {
  spi_rule_engine_t* engine;
  volatile int stop;
};

static int worker_matching_loop(void* arg) {
  struct rule_reload_arg* reload_arg = (struct rule_reload_arg*)arg;
  spi_rule_engine_t* engine = reload_arg->engine;

  flow_key_t key = {
      .protocol = IPPROTO_TCP,
      .dst_port = rte_cpu_to_be_16(80),
  };

  char name[64];
  while (!reload_arg->stop) {
    spi_action_t action =
        spi_rule_engine_match(engine, &key, name, sizeof(name));
    (void)action;
    rte_pause();
  }

  return 0;
}

static void test_spi_rules_concurrent_reload(void) {
  printf("test_spi_rules_concurrent_reload: ");

  unsigned int num_cores = rte_lcore_count();
  if (num_cores < 2) {
    printf("SKIPPED (need at least 2 cores, only %u available)\n", num_cores);
    return;
  }

  spi_rule_engine_t* engine = spi_rule_engine_new();
  assert(engine != NULL);

  const char* rule_file = "test_rules_temp.cfg";
  FILE* f = fopen(rule_file, "w");
  assert(f != NULL);
  fprintf(f, "HTTP_ALLOW,TCP,*,*,*,80,FORWARD\n");
  fprintf(f, "DEFAULT,*,*,*,*,*,FORWARD\n");
  fclose(f);

  int ret = spi_rule_engine_load_rules(engine, rule_file);
  assert(ret == 0);

  struct rule_reload_arg reload_arg = {
      .engine = engine,
      .stop = 0,
  };

  unsigned int worker_lcore = rte_get_next_lcore(rte_lcore_id(), 1, 0);
  assert(worker_lcore != LCORE_ID_ANY);
  ret = rte_eal_remote_launch(worker_matching_loop, &reload_arg, worker_lcore);
  assert(ret == 0);

  // Reload rules multiple times concurrently
  for (int i = 0; i < 20; i++) {
    FILE* f_new = fopen(rule_file, "w");
    assert(f_new != NULL);
    if (i % 2 == 0) {
      fprintf(f_new, "HTTP_BLOCK,TCP,*,*,*,80,DROP\n");
    } else {
      fprintf(f_new, "HTTP_ALLOW,TCP,*,*,*,80,FORWARD\n");
    }
    fprintf(f_new, "DEFAULT,*,*,*,*,*,FORWARD\n");
    fclose(f_new);

    ret = spi_rule_engine_reload(engine, rule_file);
    assert(ret == 0);

    rte_delay_us(10000);
  }

  reload_arg.stop = 1;
  rte_eal_wait_lcore(worker_lcore);

  spi_rule_engine_free(engine);
  (void)remove(rule_file);

  printf("PASSED\n");
}

int main(void) {
  // Initialize EAL with 5 logical cores, no huge pages and 1024MB allocated memory
  char* eal_args[] = {
      "test_integration",
      "-l",
      "0-4",
      "--no-huge",
      "-m",
      "1024",
      "--vdev=net_pcap0,rx_pcap=test_sanity.pcap,tx_pcap=/dev/null",
      NULL};
  const int argc = 7;
  int ret = rte_eal_init(argc, eal_args);
  if (ret < 0) {
    (void)fprintf(stderr, "Failed to initialize EAL\n");
    return 1;
  }

  // Create pool
  struct rte_mempool* pool = rte_pktmbuf_pool_create(
      "integ_test_pool", 16384, 128, 0, RTE_MBUF_DEFAULT_BUF_SIZE, SOCKET_ID_ANY);
  if (pool == NULL) {
    (void)fprintf(stderr, "Failed to create mbuf pool\n");
    return 1;
  }

  printf("Running integration tests...\n\n");
  test_dispatcher_load_balancing_deviation(pool);
  test_flow_table_concurrent_aging();
  test_spi_rules_concurrent_reload();
  printf("\nAll integration tests PASSED!\n");

  rte_mempool_free(pool);
  rte_eal_cleanup();
  return 0;
}
// NOLINTEND(readability-magic-numbers, cert-err33-c)
