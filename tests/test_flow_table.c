// NOLINTBEGIN(readability-magic-numbers)
#include <assert.h>
#include <generic/rte_cycles.h>
#include <netinet/in.h>
#include <rte_byteorder.h>
#include <rte_eal.h>
#include <rte_ether.h>
#include <rte_ip4.h>
#include <rte_lcore.h>
#include <rte_mbuf.h>
#include <rte_mbuf_core.h>
#include <rte_memory.h>
#include <rte_mempool.h>
#include <rte_tcp.h>
#include <rte_udp.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "common.h"
#include "flow_table.h"
#include "test_common.h"

// Helper to check if flow_key_t is completely zeroed (indicates
// invalid/unparsed packet)
static int is_key_zero(const flow_key_t* key) {
  const uint8_t* p = (const uint8_t*)key;
  for (size_t i = 0; i < sizeof(flow_key_t); i++) {
    if (p[i] != 0) {
      return 0;
    }
  }
  return 1;
}

// Test case 1: Standard TCP packet
static void test_extract_tcp(struct rte_mempool* pool) {
  struct rte_mbuf* m = rte_pktmbuf_alloc(pool);
  assert(m != NULL);

  struct rte_ether_hdr* eth = (struct rte_ether_hdr*)rte_pktmbuf_append(
      m, sizeof(struct rte_ether_hdr));
  struct rte_ipv4_hdr* ip =
      (struct rte_ipv4_hdr*)rte_pktmbuf_append(m, sizeof(struct rte_ipv4_hdr));
  struct rte_tcp_hdr* tcp =
      (struct rte_tcp_hdr*)rte_pktmbuf_append(m, sizeof(struct rte_tcp_hdr));
  assert(eth != NULL && ip != NULL && tcp != NULL);

  eth->ether_type = rte_cpu_to_be_16(RTE_ETHER_TYPE_IPV4);

  const uint8_t ihl_5 = 5;
  ip->version_ihl = (4 << 4) | ihl_5;  // IPv4, 20-byte header
  ip->src_addr = rte_cpu_to_be_32(RTE_IPV4(192, 168, 1, 10));
  ip->dst_addr = rte_cpu_to_be_32(RTE_IPV4(10, 0, 0, 20));
  ip->next_proto_id = IPPROTO_TCP;

  tcp->src_port = rte_cpu_to_be_16(12345);
  tcp->dst_port = rte_cpu_to_be_16(80);

  flow_key_t key = extract_flow_key_from_mbuf(m);

  assert(!is_key_zero(&key));
  assert(key.src_ip == ip->src_addr);
  assert(key.dst_ip == ip->dst_addr);
  assert(key.src_port == tcp->src_port);
  assert(key.dst_port == tcp->dst_port);
  assert(key.protocol == IPPROTO_TCP);

  rte_pktmbuf_free(m);
  PASS();
}

// Test case 2: Standard UDP packet
static void test_extract_udp(struct rte_mempool* pool) {
  struct rte_mbuf* m = rte_pktmbuf_alloc(pool);
  assert(m != NULL);

  struct rte_ether_hdr* eth = (struct rte_ether_hdr*)rte_pktmbuf_append(
      m, sizeof(struct rte_ether_hdr));
  struct rte_ipv4_hdr* ip =
      (struct rte_ipv4_hdr*)rte_pktmbuf_append(m, sizeof(struct rte_ipv4_hdr));
  struct rte_udp_hdr* udp =
      (struct rte_udp_hdr*)rte_pktmbuf_append(m, sizeof(struct rte_udp_hdr));
  assert(eth != NULL && ip != NULL && udp != NULL);

  eth->ether_type = rte_cpu_to_be_16(RTE_ETHER_TYPE_IPV4);

  const uint8_t ihl_5 = 5;
  ip->version_ihl = (4 << 4) | ihl_5;  // IPv4, 20-byte header
  ip->src_addr = rte_cpu_to_be_32(RTE_IPV4(172, 16, 0, 1));
  ip->dst_addr = rte_cpu_to_be_32(RTE_IPV4(8, 8, 8, 8));
  ip->next_proto_id = IPPROTO_UDP;

  udp->src_port = rte_cpu_to_be_16(5353);
  udp->dst_port = rte_cpu_to_be_16(53);

  flow_key_t key = extract_flow_key_from_mbuf(m);

  assert(!is_key_zero(&key));
  assert(key.src_ip == ip->src_addr);
  assert(key.dst_ip == ip->dst_addr);
  assert(key.src_port == udp->src_port);
  assert(key.dst_port == udp->dst_port);
  assert(key.protocol == IPPROTO_UDP);

  rte_pktmbuf_free(m);
  PASS();
}

// Test case 3: Other IP protocol (e.g., ICMP)
static void test_extract_icmp(struct rte_mempool* pool) {
  struct rte_mbuf* m = rte_pktmbuf_alloc(pool);
  assert(m != NULL);

  struct rte_ether_hdr* eth = (struct rte_ether_hdr*)rte_pktmbuf_append(
      m, sizeof(struct rte_ether_hdr));
  struct rte_ipv4_hdr* ip =
      (struct rte_ipv4_hdr*)rte_pktmbuf_append(m, sizeof(struct rte_ipv4_hdr));
  // Append some payload bytes to act as ICMP header
  const uint16_t payload_len = 8;
  void* payload = rte_pktmbuf_append(m, payload_len);
  assert(eth != NULL && ip != NULL && payload != NULL);

  eth->ether_type = rte_cpu_to_be_16(RTE_ETHER_TYPE_IPV4);

  const uint8_t ihl_5 = 5;
  ip->version_ihl = (4 << 4) | ihl_5;
  ip->src_addr = rte_cpu_to_be_32(RTE_IPV4(10, 10, 10, 10));
  ip->dst_addr = rte_cpu_to_be_32(RTE_IPV4(20, 20, 20, 20));
  ip->next_proto_id = IPPROTO_ICMP;

  flow_key_t key = extract_flow_key_from_mbuf(m);

  // ICMP should extract IPs and protocol, but ports should be 0 (since not
  // TCP/UDP)
  assert(!is_key_zero(&key));
  assert(key.src_ip == ip->src_addr);
  assert(key.dst_ip == ip->dst_addr);
  assert(key.src_port == 0);
  assert(key.dst_port == 0);
  assert(key.protocol == IPPROTO_ICMP);

  rte_pktmbuf_free(m);
  PASS();
}

// Test case 4: Non-IPv4 packet (e.g., ARP)
static void test_extract_arp(struct rte_mempool* pool) {
  struct rte_mbuf* m = rte_pktmbuf_alloc(pool);
  assert(m != NULL);

  struct rte_ether_hdr* eth = (struct rte_ether_hdr*)rte_pktmbuf_append(
      m, sizeof(struct rte_ether_hdr));
  // Append dummy ARP payload
  const uint16_t arp_payload_len = 28;
  void* arp = rte_pktmbuf_append(m, arp_payload_len);
  assert(eth != NULL && arp != NULL);

  eth->ether_type = rte_cpu_to_be_16(RTE_ETHER_TYPE_ARP);

  flow_key_t key = extract_flow_key_from_mbuf(m);

  // Non-IPv4 should result in a completely zeroed flow key
  assert(is_key_zero(&key));

  rte_pktmbuf_free(m);
  PASS();
}

// Test case 5: IPv4 with Options (Variable IHL)
static void test_extract_tcp_with_options(struct rte_mempool* pool) {
  struct rte_mbuf* m = rte_pktmbuf_alloc(pool);
  assert(m != NULL);

  struct rte_ether_hdr* eth = (struct rte_ether_hdr*)rte_pktmbuf_append(
      m, sizeof(struct rte_ether_hdr));
  // IPv4 Header with 4 additional bytes of options (IHL = 6 -> 24 bytes)
  struct rte_ipv4_hdr* ip = (struct rte_ipv4_hdr*)rte_pktmbuf_append(
      m, sizeof(struct rte_ipv4_hdr) + 4);
  struct rte_tcp_hdr* tcp =
      (struct rte_tcp_hdr*)rte_pktmbuf_append(m, sizeof(struct rte_tcp_hdr));
  assert(eth != NULL && ip != NULL && tcp != NULL);

  eth->ether_type = rte_cpu_to_be_16(RTE_ETHER_TYPE_IPV4);

  const uint8_t ihl_6 = 6;
  ip->version_ihl = (4 << 4) | ihl_6;  // IPv4, 24-byte header (options)
  ip->src_addr = rte_cpu_to_be_32(RTE_IPV4(192, 168, 2, 50));
  ip->dst_addr = rte_cpu_to_be_32(RTE_IPV4(10, 0, 0, 5));
  ip->next_proto_id = IPPROTO_TCP;

  tcp->src_port = rte_cpu_to_be_16(9999);
  tcp->dst_port = rte_cpu_to_be_16(8080);

  flow_key_t key = extract_flow_key_from_mbuf(m);

  assert(!is_key_zero(&key));
  assert(key.src_ip == ip->src_addr);
  assert(key.dst_ip == ip->dst_addr);
  assert(key.src_port == tcp->src_port);
  assert(key.dst_port == tcp->dst_port);
  assert(key.protocol == IPPROTO_TCP);

  rte_pktmbuf_free(m);
  PASS();
}

static void test_flow_table_lifecycle(void) {
  flow_table_t* table =
      flow_table_new(DEFAULT_FLOW_CAPACITY, SOCKET_ID_ANY, DEFAULT_TIMEOUT_SEC);
  assert(table != NULL);

  flow_table_stats_t stats;
  int ret = flow_table_get_stats(table, &stats);
  assert(ret == 0);
  assert(stats.active_flows == 0);
  assert(stats.created_flows == 0);
  assert(stats.deleted_flows == 0);
  assert(stats.timeout_flows == 0);

  // Register worker thread 0
  ret = flow_table_register_thread(table, 0);
  assert(ret == 0);
  flow_table_thread_online(table, 0);

  flow_key_t key;
  memset(&key, 0, sizeof(flow_key_t));
  key.src_ip = rte_cpu_to_be_32(RTE_IPV4(10, 0, 0, 1));
  key.dst_ip = rte_cpu_to_be_32(RTE_IPV4(10, 0, 0, 2));
  key.src_port = rte_cpu_to_be_16(1234);
  key.dst_port = rte_cpu_to_be_16(80);
  key.protocol = IPPROTO_TCP;

  flow_entry_t* entry = NULL;
  ret = flow_table_add(table, &key, 0, &entry);
  assert(ret == 0);
  assert(entry != NULL);

  flow_entry_t* found = NULL;
  ret = flow_table_lookup(table, &key, &found);
  assert(ret >= 0);
  assert(found == entry);

  flow_table_thread_offline(table, 0);
  flow_table_unregister_thread(table, 0);
  flow_table_free(table);
  PASS();
}

static void test_flow_table_rcu_reclaim(void) {
  flow_table_t* table =
      flow_table_new(DEFAULT_FLOW_CAPACITY, SOCKET_ID_ANY, DEFAULT_TIMEOUT_SEC);
  assert(table != NULL);

  // Register threads 0 and 1
  assert(flow_table_register_thread(table, 0) == 0);
  assert(flow_table_register_thread(table, 1) == 0);
  flow_table_thread_online(table, 0);
  flow_table_thread_online(table, 1);

  unsigned int init_avail = rte_mempool_avail_count(table->flow_entry_pool);

  flow_key_t key;
  memset(&key, 0, sizeof(flow_key_t));
  key.src_ip = rte_cpu_to_be_32(RTE_IPV4(192, 168, 1, 1));
  key.dst_ip = rte_cpu_to_be_32(RTE_IPV4(192, 168, 1, 2));
  key.protocol = IPPROTO_UDP;

  flow_entry_t* entry = NULL;
  assert(flow_table_add(table, &key, 0, &entry) == 0);

  unsigned int after_add_avail =
      rte_mempool_avail_count(table->flow_entry_pool);
  assert(after_add_avail == init_avail - 1);

  // Simulate timeout by backdating last_seen_at_tsc
  uint64_t tsc_hz = rte_get_tsc_hz();
  const uint64_t entry_live_for_seconds = 10;
  entry->last_seen_at_tsc =
      rte_get_tsc_cycles() - (entry_live_for_seconds * tsc_hz);

  // Run aging. This will delete the key from the hash table and queue to RCU.
  uint32_t next_idx = 0;
  assert(flow_table_aging_cleanup_chunk(table, &next_idx, table->capacity) ==
         0);

  // Verification: lookup should fail now
  flow_entry_t* found = NULL;
  assert(flow_table_lookup(table, &key, &found) < 0);

  // Verification: since threads 0 and 1 are online and haven't reported
  // quiescent state yet, the entry must NOT be reclaimed/freed to the mempool.
  unsigned int after_aging_avail =
      rte_mempool_avail_count(table->flow_entry_pool);
  assert(after_aging_avail == after_add_avail);

  // Thread 0 reports quiescent state
  flow_table_quiescent_state(table, 0);
  next_idx = 0;
  assert(flow_table_aging_cleanup_chunk(table, &next_idx, table->capacity) ==
         0);
  // Still not reclaimed because thread 1 has not reported quiescent state
  assert(rte_mempool_avail_count(table->flow_entry_pool) == after_add_avail);

  // Thread 1 reports quiescent state
  flow_table_quiescent_state(table, 1);
  next_idx = 0;
  assert(flow_table_aging_cleanup_chunk(table, &next_idx, table->capacity) ==
         0);

  // Now it must be reclaimed! Avail count should go back to init_avail.
  assert(rte_mempool_avail_count(table->flow_entry_pool) == init_avail);

  flow_table_thread_offline(table, 0);
  flow_table_thread_offline(table, 1);
  flow_table_unregister_thread(table, 0);
  flow_table_unregister_thread(table, 1);
  flow_table_free(table);
  PASS();
}

static void test_flow_table_lookup_bulk(void) {
  flow_table_t* table =
      flow_table_new(DEFAULT_FLOW_CAPACITY, SOCKET_ID_ANY, DEFAULT_TIMEOUT_SEC);
  assert(table != NULL);

  // Register worker thread 0
  assert(flow_table_register_thread(table, 0) == 0);
  flow_table_thread_online(table, 0);

  // Create and insert 3 flow keys
  flow_key_t keys_in[3];
  flow_entry_t* entries_in[3];

  for (int i = 0; i < 3; i++) {
    memset(&keys_in[i], 0, sizeof(flow_key_t));
    keys_in[i].src_ip = rte_cpu_to_be_32(RTE_IPV4(10, 0, 0, i + 1));
    keys_in[i].dst_ip = rte_cpu_to_be_32(RTE_IPV4(20, 0, 0, i + 1));
    keys_in[i].src_port = rte_cpu_to_be_16(1000 + i);
    keys_in[i].dst_port = rte_cpu_to_be_16(80);
    keys_in[i].protocol = IPPROTO_TCP;

    assert(flow_table_add(table, &keys_in[i], 0, &entries_in[i]) == 0);
  }

  // Create batch array of 8 keys: 3 matching keys (indices 0, 2, 5) and 5
  // misses
  const flow_key_t* bulk_keys[8];
  flow_key_t miss_keys[5];

  for (int i = 0; i < 5; i++) {
    memset(&miss_keys[i], 0, sizeof(flow_key_t));
    miss_keys[i].src_ip = rte_cpu_to_be_32(RTE_IPV4(10, 99, 99, i + 1));
    miss_keys[i].dst_ip = rte_cpu_to_be_32(RTE_IPV4(20, 99, 99, i + 1));
    miss_keys[i].src_port = rte_cpu_to_be_16(5000 + i);
    miss_keys[i].dst_port = rte_cpu_to_be_16(80);
    miss_keys[i].protocol = IPPROTO_TCP;
  }

  bulk_keys[0] = &keys_in[0];
  bulk_keys[1] = &miss_keys[0];
  bulk_keys[2] = &keys_in[1];
  bulk_keys[3] = &miss_keys[1];
  bulk_keys[4] = &miss_keys[2];
  bulk_keys[5] = &keys_in[2];
  bulk_keys[6] = &miss_keys[3];
  bulk_keys[7] = &miss_keys[4];

  flow_entry_t* bulk_entries[8];
  uint64_t hit_mask = 0;

  int ret =
      flow_table_lookup_bulk(table, bulk_keys, 8, &hit_mask, bulk_entries);
  assert(ret >= 0);

  // hit_mask should have bits 0, 2, 5 set (binary 100101 = 0x25)
  assert(hit_mask == 0x25);

  // Check matching pointers
  assert(bulk_entries[0] == entries_in[0]);
  assert(bulk_entries[2] == entries_in[1]);
  assert(bulk_entries[5] == entries_in[2]);

  flow_table_thread_offline(table, 0);
  flow_table_unregister_thread(table, 0);
  flow_table_free(table);
  PASS();
}

int main(void) {
  // Initialize EAL in no-huge mode with core 0 and 1024MB allocated memory
  char* eal_args[] = {
      "test_flow_table", "-l", "0", "--no-huge", "-m", "1024", NULL};
  const int argc = 6;
  int ret = rte_eal_init(argc, eal_args);
  if (ret < 0) {
    (void)fprintf(stderr, "Failed to initialize EAL\n");
    return 1;
  }

  const unsigned int mempool_size = 1024;
  const unsigned int cache_size = 128;
  // Create a packet mbuf pool
  struct rte_mempool* pool =
      rte_pktmbuf_pool_create("test_pool", mempool_size, cache_size, 0,
                              RTE_MBUF_DEFAULT_BUF_SIZE, (int)rte_socket_id());
  if (pool == NULL) {
    (void)fprintf(stderr, "Failed to create mbuf pool\n");
    return 1;
  }

  printf("Running flow_table tests...\n\n");

  test_extract_tcp(pool);
  test_extract_udp(pool);
  test_extract_icmp(pool);
  test_extract_arp(pool);
  test_extract_tcp_with_options(pool);

  test_flow_table_lifecycle();
  test_flow_table_rcu_reclaim();
  test_flow_table_lookup_bulk();

  printf("\nAll flow_table tests PASSED!\n");

  // Free memory pool
  rte_mempool_free(pool);
  rte_eal_cleanup();

  return 0;
}
// NOLINTEND(readability-magic-numbers)
