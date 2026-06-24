#include "flow_table.h"
#include <netinet/in.h>
#include <rte_byteorder.h>
#include <rte_ether.h>
#include <rte_ip4.h>
#include <rte_mbuf_core.h>
#include <rte_tcp.h>
#include <rte_udp.h>
#include <string.h>

flow_key_t extract_flow_key_from_mbuf(struct rte_mbuf *m) {
  flow_key_t key;
  // Make it the default key for all types of traffic.
  memset(&key, 0, sizeof(key));

  struct rte_ether_hdr *eth_hdr = rte_pktmbuf_mtod(m, struct rte_ether_hdr *);

  uint16_t ether_type = rte_be_to_cpu_16(eth_hdr->ether_type);

  if (ether_type != RTE_ETHER_TYPE_IPV4) {
    // Other type of traffic, don't really care
    return key;
  }

  struct rte_ipv4_hdr *ip_hdr = (struct rte_ipv4_hdr *)(eth_hdr + 1);

  key.src_ip = ip_hdr->src_addr;
  key.dst_ip = ip_hdr->dst_addr;
  key.protocol = ip_hdr->next_proto_id;

  uint32_t ip_hdr_len = (ip_hdr->version_ihl & RTE_IPV4_HDR_IHL_MASK) * 4;

  if (key.protocol == IPPROTO_TCP) {
    struct rte_tcp_hdr *tcp_hdr =
        (struct rte_tcp_hdr *)(((char *)ip_hdr) + ip_hdr_len);
    key.src_port = tcp_hdr->src_port;
    key.dst_port = tcp_hdr->dst_port;
  } else if (key.protocol == IPPROTO_UDP) {
    struct rte_udp_hdr *udp_hdr =
        (struct rte_udp_hdr *)(((char *)ip_hdr) + ip_hdr_len);
    key.src_port = udp_hdr->src_port;
    key.dst_port = udp_hdr->dst_port;
  }

  return key;
}
