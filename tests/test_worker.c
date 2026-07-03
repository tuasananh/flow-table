// NOLINTBEGIN(readability-magic-numbers)

#include <asm-generic/errno-base.h>
#include <assert.h>
#include <generic/rte_cycles.h>
#include <rte_byteorder.h>
#include <rte_cycles.h>
#include <rte_eal.h>
#include <rte_errno.h>
#include <rte_ether.h>
#include <rte_ip4.h>
#include <rte_launch.h>
#include <rte_lcore.h>
#include <rte_mbuf.h>
#include <rte_mbuf_core.h>
#include <rte_memory.h>
#include <rte_mempool.h>
#include <rte_ring.h>
#include <rte_tcp.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>

#include "common.h"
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
  assert(stats.tx_queue_dropped_packets == 0);
  assert(stats.total_bytes == 0);
}

static void test_worker_lifecycle(void) {
  flow_table_t* table =
      flow_table_new(DEFAULT_FLOW_CAPACITY, SOCKET_ID_ANY, DEFAULT_TIMEOUT_SEC);
  assert(table != NULL);

  // Create a worker on lcore 0 (or next lcore if available)
  unsigned int lcore_id = rte_lcore_id();
  const unsigned int RING_SIZE = 1024;
  worker_t* worker = worker_new(0, lcore_id, table, NULL, RING_SIZE, 0);

  verify_worker_properties(worker, lcore_id, table);
  verify_worker_initial_stats(worker);

  // Clear stats
  worker_clear_stats(worker);

  worker_free(worker);
  flow_table_free(table);
  PASS();
}

static void test_worker_invalid_params(void) {
  flow_table_t* table =
      flow_table_new(DEFAULT_FLOW_CAPACITY, SOCKET_ID_ANY, DEFAULT_TIMEOUT_SEC);
  assert(table != NULL);

  // 1. Invalid ring size (not power of 2)
  worker_t* w1 = worker_new(0, rte_lcore_id(), table, NULL, 1000, 0);
  assert(w1 == NULL);
  assert(rte_errno == EINVAL);

  // 2. NULL flow table
  worker_t* w2 = worker_new(0, rte_lcore_id(), NULL, NULL, 1024, 0);
  assert(w2 == NULL);
  assert(rte_errno == EINVAL);

  // 3. Invalid port ID
  worker_t* w3 = worker_new(0, rte_lcore_id(), table, NULL, 1024, 999);
  assert(w3 == NULL);
  assert(rte_errno == ENODEV);

  flow_table_free(table);
  PASS();
}

static void test_worker_thread_termination(void) {
  flow_table_t* table =
      flow_table_new(DEFAULT_FLOW_CAPACITY, SOCKET_ID_ANY, DEFAULT_TIMEOUT_SEC);
  assert(table != NULL);

  unsigned int worker_lcore = 1;
  if (rte_lcore_is_enabled(worker_lcore)) {
    worker_t* worker = worker_new(0, worker_lcore, table, NULL, 1024, 0);
    assert(worker != NULL);

    int ret = rte_eal_remote_launch(worker_process_loop, worker, worker_lcore);
    assert(ret == 0);
    rte_delay_us(100000);  // 100ms

    atomic_store_explicit(&worker->should_stop, true, memory_order_relaxed);

    ret = rte_eal_wait_lcore(worker_lcore);
    assert(ret == 0);

    worker_free(worker);
  }

  flow_table_free(table);
  PASS();
}

static void test_worker_packet_processing(void) {
  flow_table_t* table =
      flow_table_new(DEFAULT_FLOW_CAPACITY, SOCKET_ID_ANY, DEFAULT_TIMEOUT_SEC);
  assert(table != NULL);

  struct rte_mempool* pool = rte_pktmbuf_pool_create(
      "wrk_test_pool", 128, 0, 0, RTE_MBUF_DEFAULT_BUF_SIZE, SOCKET_ID_ANY);
  assert(pool != NULL);

  unsigned int worker_lcore = 1;
  if (rte_lcore_is_enabled(worker_lcore)) {
    worker_t* worker = worker_new(0, worker_lcore, table, NULL, 1024, 0);
    assert(worker != NULL);

    struct rte_mbuf* m = rte_pktmbuf_alloc(pool);
    assert(m != NULL);

    struct rte_ether_hdr* eth = (struct rte_ether_hdr*)rte_pktmbuf_append(
        m, sizeof(struct rte_ether_hdr));
    struct rte_ipv4_hdr* ip = (struct rte_ipv4_hdr*)rte_pktmbuf_append(
        m, sizeof(struct rte_ipv4_hdr));
    struct rte_tcp_hdr* tcp =
        (struct rte_tcp_hdr*)rte_pktmbuf_append(m, sizeof(struct rte_tcp_hdr));
    assert(eth != NULL && ip != NULL && tcp != NULL);

    eth->ether_type = rte_cpu_to_be_16(RTE_ETHER_TYPE_IPV4);

    const uint8_t ihl_5 = 5;
    ip->version_ihl = (4 << 4) | ihl_5;
    ip->src_addr = rte_cpu_to_be_32(RTE_IPV4(10, 0, 0, 1));
    ip->dst_addr = rte_cpu_to_be_32(RTE_IPV4(10, 0, 0, 2));
    ip->next_proto_id = IPPROTO_TCP;

    tcp->src_port = rte_cpu_to_be_16(1234);
    tcp->dst_port = rte_cpu_to_be_16(80);

    uint32_t expected_len = m->pkt_len;

    int ret = rte_ring_enqueue(worker->rx_ring, m);
    assert(ret == 0);

    ret = rte_eal_remote_launch(worker_process_loop, worker, worker_lcore);
    assert(ret == 0);

    rte_delay_us(100000);  // 100ms

    atomic_store_explicit(&worker->should_stop, true, memory_order_relaxed);

    ret = rte_eal_wait_lcore(worker_lcore);
    assert(ret == 0);

    worker_stats_t stats;
    worker_get_stats(worker, &stats);

    assert(stats.received_packets == 1);
    assert(stats.forwarded_packets == 0);
    assert(stats.tx_queue_dropped_packets == 1);
    assert(stats.total_bytes == expected_len);
    assert(stats.traffic[TRAFFIC_TCP] == 1);
    assert(stats.traffic[TRAFFIC_HTTP] == 1);

    worker_free(worker);
  }

  rte_mempool_free(pool);
  flow_table_free(table);
  PASS();
}

int main(void) {
  char* eal_args[] = {
      "test_worker",
      "-l",
      "0,1",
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
  test_worker_invalid_params();
  test_worker_thread_termination();
  test_worker_packet_processing();
  printf("\nAll worker tests PASSED!\n");

  rte_eal_cleanup();
  return 0;
}
// NOLINTEND(readability-magic-numbers)
