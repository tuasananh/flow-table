// NOLINTBEGIN(readability-magic-numbers)
#include <assert.h>
#include <rte_byteorder.h>
#include <rte_cycles.h>
#include <rte_eal.h>
#include <rte_ether.h>
#include <rte_ip4.h>
#include <rte_mbuf.h>
#include <rte_mbuf_core.h>
#include <rte_memory.h>
#include <rte_mempool.h>
#include <rte_ring.h>
#include <rte_ring_core.h>
#include <stdio.h>
#include <string.h>

#include "common.h"
#include "dispatcher.h"
#include "flow_table.h"
#include "test_common.h"

static void test_dispatcher_flow_affinity(struct rte_mempool* pool) {
  flow_table_t* table = flow_table_new(SOCKET_ID_ANY, DEFAULT_TIMEOUT_SEC);
  assert(table != NULL);

  // Register worker thread 0
  assert(flow_table_register_thread(table, 0) == 0);
  flow_table_thread_online(table, 0);

  // Create 4 Worker Rings
  struct rte_ring* rings[4];
  for (int i = 0; i < 4; i++) {
    char name[32];
    (void)snprintf(name, sizeof(name), "test_ring_m1_%d", i);
    rings[i] = rte_ring_create(name, 1024, SOCKET_ID_ANY,
                               RING_F_SP_ENQ | RING_F_SC_DEQ);
    assert(rings[i] != NULL);
  }

  dispatcher_t dispatcher = {.table = table,
                             .worker_rings = rings,
                             .num_workers = 4,
                             .rx_port_id = 0,
                             .stats = {0}};

  struct rte_mbuf* pkts[4];
  for (int i = 0; i < 4; i++) {
    pkts[i] = rte_pktmbuf_alloc(pool);
    assert(pkts[i] != NULL);

    struct rte_ether_hdr* eth = (struct rte_ether_hdr*)rte_pktmbuf_append(
        pkts[i], sizeof(struct rte_ether_hdr));
    struct rte_ipv4_hdr* ip = (struct rte_ipv4_hdr*)rte_pktmbuf_append(
        pkts[i], sizeof(struct rte_ipv4_hdr));
    assert(eth != NULL && ip != NULL);
    eth->ether_type = rte_cpu_to_be_16(RTE_ETHER_TYPE_IPV4);
    ip->dst_addr = rte_cpu_to_be_32(RTE_IPV4(192, 168, 1, 1));
    ip->next_proto_id = IPPROTO_TCP;
    ip->version_ihl = (4 << 4) | 5;
  }

  // Setup IPs:
  // pkts[0] -> 10.0.0.1 (maps to ring 1)
  // pkts[1] -> 10.0.0.2 (maps to ring 2)
  // pkts[2] -> 10.0.0.1 (maps to ring 1, same flow)
  // pkts[3] -> 10.0.0.3 (maps to ring 3)
  ((struct rte_ipv4_hdr*)((char*)rte_pktmbuf_mtod(pkts[0], char*) +
                          sizeof(struct rte_ether_hdr)))
      ->src_addr = rte_cpu_to_be_32(RTE_IPV4(10, 0, 0, 1));
  ((struct rte_ipv4_hdr*)((char*)rte_pktmbuf_mtod(pkts[1], char*) +
                          sizeof(struct rte_ether_hdr)))
      ->src_addr = rte_cpu_to_be_32(RTE_IPV4(10, 0, 0, 2));
  ((struct rte_ipv4_hdr*)((char*)rte_pktmbuf_mtod(pkts[2], char*) +
                          sizeof(struct rte_ether_hdr)))
      ->src_addr = rte_cpu_to_be_32(RTE_IPV4(10, 0, 0, 1));
  ((struct rte_ipv4_hdr*)((char*)rte_pktmbuf_mtod(pkts[3], char*) +
                          sizeof(struct rte_ether_hdr)))
      ->src_addr = rte_cpu_to_be_32(RTE_IPV4(10, 0, 0, 3));

  int routed = dispatch_packet_burst(&dispatcher, pkts, 4);
  assert(routed == 4);
  assert(dispatcher.stats.routed_packets == 4);
  assert(dispatcher.stats.ring_full_dropped_packets == 0);

  // Check counts
  assert(rte_ring_count(rings[0]) == 0);
  assert(rte_ring_count(rings[1]) == 2);
  assert(rte_ring_count(rings[2]) == 1);
  assert(rte_ring_count(rings[3]) == 1);

  // Cleanup
  struct rte_mbuf* m_out = NULL;
  for (int r = 0; r < 4; r++) {
    while (rte_ring_dequeue(rings[r], (void**)&m_out) == 0) {
      rte_pktmbuf_free(m_out);
    }
    rte_ring_free(rings[r]);
  }

  flow_table_thread_offline(table, 0);
  flow_table_unregister_thread(table, 0);
  flow_table_free(table);
  PASS();
}

static void test_dispatcher_ring_full(struct rte_mempool* pool) {
  flow_table_t* table = flow_table_new(SOCKET_ID_ANY, DEFAULT_TIMEOUT_SEC);
  assert(table != NULL);

  assert(flow_table_register_thread(table, 0) == 0);
  flow_table_thread_online(table, 0);

  // Create a worker ring of size 2 (holds max 1 packet)
  struct rte_ring* rings[1];
  rings[0] = rte_ring_create("test_ring_full", 2, SOCKET_ID_ANY,
                             RING_F_SP_ENQ | RING_F_SC_DEQ);
  assert(rings[0] != NULL);

  dispatcher_t dispatcher = {.table = table,
                             .worker_rings = rings,
                             .num_workers = 1,
                             .rx_port_id = 0,
                             .stats = {0}};

  unsigned int init_avail = rte_mempool_avail_count(pool);

  struct rte_mbuf* pkts[3];
  for (int i = 0; i < 3; i++) {
    pkts[i] = rte_pktmbuf_alloc(pool);
    assert(pkts[i] != NULL);

    struct rte_ether_hdr* eth = (struct rte_ether_hdr*)rte_pktmbuf_append(
        pkts[i], sizeof(struct rte_ether_hdr));
    struct rte_ipv4_hdr* ip = (struct rte_ipv4_hdr*)rte_pktmbuf_append(
        pkts[i], sizeof(struct rte_ipv4_hdr));
    assert(eth != NULL && ip != NULL);
    eth->ether_type = rte_cpu_to_be_16(RTE_ETHER_TYPE_IPV4);
    ip->src_addr = rte_cpu_to_be_32(RTE_IPV4(10, 0, 0, 1));  // Map to ring 0
    ip->dst_addr = rte_cpu_to_be_32(RTE_IPV4(192, 168, 1, 1));
    ip->next_proto_id = IPPROTO_TCP;
    ip->version_ihl = (4 << 4) | 5;
  }

  int routed = dispatch_packet_burst(&dispatcher, pkts, 3);
  // Ring of size 2 holds exactly 1 packet. So 1 packet is routed, 2 are
  // dropped.
  assert(routed == 1);
  assert(dispatcher.stats.routed_packets == 1);
  assert(dispatcher.stats.ring_full_dropped_packets == 2);
  assert(rte_ring_count(rings[0]) == 1);

  // Dropped packets must be freed back to the mempool.
  unsigned int after_drop_avail = rte_mempool_avail_count(pool);
  assert(after_drop_avail == init_avail - 1);

  // Cleanup
  struct rte_mbuf* m_out = NULL;
  while (rte_ring_dequeue(rings[0], (void**)&m_out) == 0) {
    rte_pktmbuf_free(m_out);
  }
  rte_ring_free(rings[0]);
  flow_table_thread_offline(table, 0);
  flow_table_unregister_thread(table, 0);
  flow_table_free(table);
  PASS();
}

int main(void) {
  char* eal_args[] = {
      "test_dispatcher", "-l", "0", "--no-huge", "-m", "1024", NULL};

  const int eal_argc = 6;
  int ret = rte_eal_init(eal_argc, eal_args);
  if (ret < 0) {
    (void)fprintf(stderr, "Failed to initialize EAL\n");
    return 1;
  }

  struct rte_mempool* pool = rte_pktmbuf_pool_create(
      "disp_test_pool", 1024, 128, 0, RTE_MBUF_DEFAULT_BUF_SIZE, SOCKET_ID_ANY);
  if (pool == NULL) {
    (void)fprintf(stderr, "Failed to create mbuf pool\n");
    return 1;
  }

  printf("Running dispatcher tests...\n\n");
  test_dispatcher_flow_affinity(pool);
  test_dispatcher_ring_full(pool);
  printf("\nAll dispatcher tests PASSED!\n");

  rte_mempool_free(pool);
  rte_eal_cleanup();
  return 0;
}
// NOLINTEND(readability-magic-numbers)
