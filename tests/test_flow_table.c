#include "flow_table.h"
#include "test_common.h"
#include <assert.h>
#include <netinet/in.h>
#include <rte_byteorder.h>
#include <rte_eal.h>
#include <rte_ether.h>
#include <rte_ip4.h>
#include <rte_mbuf.h>
#include <rte_tcp.h>
#include <rte_udp.h>
#include <stdio.h>
#include <string.h>

// Helper to check if flow_key_t is completely zeroed (indicates
// invalid/unparsed packet)
static int is_key_zero(const flow_key_t *key) {
  const uint8_t *p = (const uint8_t *)key;
  for (size_t i = 0; i < sizeof(flow_key_t); i++) {
    if (p[i] != 0)
      return 0;
  }
  return 1;
}

// Test case 1: Standard TCP packet
void test_extract_tcp(struct rte_mempool *pool) {
  struct rte_mbuf *m = rte_pktmbuf_alloc(pool);
  assert(m != NULL);

  struct rte_ether_hdr *eth = (struct rte_ether_hdr *)rte_pktmbuf_append(
      m, sizeof(struct rte_ether_hdr));
  struct rte_ipv4_hdr *ip =
      (struct rte_ipv4_hdr *)rte_pktmbuf_append(m, sizeof(struct rte_ipv4_hdr));
  struct rte_tcp_hdr *tcp =
      (struct rte_tcp_hdr *)rte_pktmbuf_append(m, sizeof(struct rte_tcp_hdr));
  assert(eth != NULL && ip != NULL && tcp != NULL);

  eth->ether_type = rte_cpu_to_be_16(RTE_ETHER_TYPE_IPV4);

  ip->version_ihl = (4 << 4) | 5; // IPv4, 20-byte header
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
void test_extract_udp(struct rte_mempool *pool) {
  struct rte_mbuf *m = rte_pktmbuf_alloc(pool);
  assert(m != NULL);

  struct rte_ether_hdr *eth = (struct rte_ether_hdr *)rte_pktmbuf_append(
      m, sizeof(struct rte_ether_hdr));
  struct rte_ipv4_hdr *ip =
      (struct rte_ipv4_hdr *)rte_pktmbuf_append(m, sizeof(struct rte_ipv4_hdr));
  struct rte_udp_hdr *udp =
      (struct rte_udp_hdr *)rte_pktmbuf_append(m, sizeof(struct rte_udp_hdr));
  assert(eth != NULL && ip != NULL && udp != NULL);

  eth->ether_type = rte_cpu_to_be_16(RTE_ETHER_TYPE_IPV4);

  ip->version_ihl = (4 << 4) | 5; // IPv4, 20-byte header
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
void test_extract_icmp(struct rte_mempool *pool) {
  struct rte_mbuf *m = rte_pktmbuf_alloc(pool);
  assert(m != NULL);

  struct rte_ether_hdr *eth = (struct rte_ether_hdr *)rte_pktmbuf_append(
      m, sizeof(struct rte_ether_hdr));
  struct rte_ipv4_hdr *ip =
      (struct rte_ipv4_hdr *)rte_pktmbuf_append(m, sizeof(struct rte_ipv4_hdr));
  // Append some payload bytes to act as ICMP header
  void *payload = rte_pktmbuf_append(m, 8);
  assert(eth != NULL && ip != NULL && payload != NULL);

  eth->ether_type = rte_cpu_to_be_16(RTE_ETHER_TYPE_IPV4);

  ip->version_ihl = (4 << 4) | 5;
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
void test_extract_arp(struct rte_mempool *pool) {
  struct rte_mbuf *m = rte_pktmbuf_alloc(pool);
  assert(m != NULL);

  struct rte_ether_hdr *eth = (struct rte_ether_hdr *)rte_pktmbuf_append(
      m, sizeof(struct rte_ether_hdr));
  // Append dummy ARP payload
  void *arp = rte_pktmbuf_append(m, 28);
  assert(eth != NULL && arp != NULL);

  eth->ether_type = rte_cpu_to_be_16(RTE_ETHER_TYPE_ARP);

  flow_key_t key = extract_flow_key_from_mbuf(m);

  // Non-IPv4 should result in a completely zeroed flow key
  assert(is_key_zero(&key));

  rte_pktmbuf_free(m);
  PASS();
}

// Test case 5: IPv4 with Options (Variable IHL)
void test_extract_tcp_with_options(struct rte_mempool *pool) {
  struct rte_mbuf *m = rte_pktmbuf_alloc(pool);
  assert(m != NULL);

  struct rte_ether_hdr *eth = (struct rte_ether_hdr *)rte_pktmbuf_append(
      m, sizeof(struct rte_ether_hdr));
  // IPv4 Header with 4 additional bytes of options (IHL = 6 -> 24 bytes)
  struct rte_ipv4_hdr *ip = (struct rte_ipv4_hdr *)rte_pktmbuf_append(
      m, sizeof(struct rte_ipv4_hdr) + 4);
  struct rte_tcp_hdr *tcp =
      (struct rte_tcp_hdr *)rte_pktmbuf_append(m, sizeof(struct rte_tcp_hdr));
  assert(eth != NULL && ip != NULL && tcp != NULL);

  eth->ether_type = rte_cpu_to_be_16(RTE_ETHER_TYPE_IPV4);

  ip->version_ihl = (4 << 4) | 6; // IPv4, 24-byte header (including options)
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

int main(void) {
  // Initialize EAL in no-huge mode with core 0
  char *eal_args[] = {"test_flow_table", "-l", "0", "--no-huge", NULL};
  int ret = rte_eal_init(4, eal_args);
  if (ret < 0) {
    fprintf(stderr, "Failed to initialize EAL\n");
    return 1;
  }

  // Create a packet mbuf pool
  struct rte_mempool *pool = rte_pktmbuf_pool_create(
      "test_pool", 1024, 128, 0, RTE_MBUF_DEFAULT_BUF_SIZE, rte_socket_id());
  if (pool == NULL) {
    fprintf(stderr, "Failed to create mbuf pool\n");
    return 1;
  }

  printf("Running flow_table tests...\n\n");

  test_extract_tcp(pool);
  test_extract_udp(pool);
  test_extract_icmp(pool);
  test_extract_arp(pool);
  test_extract_tcp_with_options(pool);

  printf("\nAll flow_table tests PASSED!\n");

  // Free memory pool
  rte_mempool_free(pool);
  rte_eal_cleanup();

  return 0;
}
