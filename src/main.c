#include <arpa/inet.h>
#include <generic/rte_byteorder.h>
#include <netinet/in.h>
#include <rte_byteorder.h>
#include <rte_common.h>
#include <rte_debug.h>
#include <rte_eal.h>
#include <rte_ethdev.h>
#include <rte_ether.h>
#include <rte_ip4.h>
#include <rte_launch.h>
#include <rte_lcore.h>
#include <rte_mbuf.h>
#include <rte_mbuf_core.h>
#include <rte_mempool.h>
#include <rte_tcp.h>
#include <rte_udp.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <time.h>

static void format_ipv4_addr(rte_be32_t ip, char* buf, size_t size) {
  struct in_addr addr;
  addr.s_addr = ip;
  inet_ntop(AF_INET, &addr, buf, size);
}

static void print_packet_info(struct rte_mbuf* m) {
  time_t raw_time;
  struct tm time_info;
  const size_t MAX_LEN = 32;
  char time_str[MAX_LEN];

  (void)time(&raw_time);

  localtime_r(&raw_time, &time_info);

  (void)strftime(time_str, sizeof(time_str), "%Y-%m-%d %H:%M:%S", &time_info);

  printf("[%s]\n", time_str);
  // Get the pointer to the start of packet data
  struct rte_ether_hdr* eth_hdr = rte_pktmbuf_mtod(m, struct rte_ether_hdr*);

  char src_mac[RTE_ETHER_ADDR_FMT_SIZE];
  char dst_mac[RTE_ETHER_ADDR_FMT_SIZE];
  rte_ether_format_addr(src_mac, sizeof(src_mac), &eth_hdr->src_addr);
  rte_ether_format_addr(dst_mac, sizeof(dst_mac), &eth_hdr->dst_addr);

  uint16_t ether_type = rte_be_to_cpu_16(eth_hdr->ether_type);

  printf("L2: MAC Src=%s -> Dst=%s (Type=0x%04X)\n", src_mac, dst_mac,
         ether_type);

  if (ether_type == RTE_ETHER_TYPE_IPV4) {
    // The IPv4 Header is directly after the Ethernet Header
    struct rte_ipv4_hdr* ip_hdr = (struct rte_ipv4_hdr*)(eth_hdr + 1);

    char src_ip[INET_ADDRSTRLEN];
    char dst_ip[INET_ADDRSTRLEN];

    format_ipv4_addr(ip_hdr->src_addr, src_ip, sizeof(src_ip));
    format_ipv4_addr(ip_hdr->dst_addr, dst_ip, sizeof(dst_ip));

    printf("  L3: IPv4 Src=%s -> Dst=%s, Protocol=%u\n", src_ip, dst_ip,
           ip_hdr->next_proto_id);

    // Number of bytes of the header
    uint32_t ip_hdr_len = (ip_hdr->version_ihl & RTE_IPV4_HDR_IHL_MASK) * 4;

    if (ip_hdr->next_proto_id == IPPROTO_TCP) {
      struct rte_tcp_hdr* tcp_hdr =
          (struct rte_tcp_hdr*)(((char*)ip_hdr) + ip_hdr_len);

      uint16_t src_port = rte_be_to_cpu_16(tcp_hdr->src_port);
      uint16_t dst_port = rte_be_to_cpu_16(tcp_hdr->dst_port);

      printf("    L4: TCP Port Src=%u -> Dst=%u\n", src_port, dst_port);
    } else if (ip_hdr->next_proto_id == IPPROTO_UDP) {
      struct rte_udp_hdr* udp_hdr =
          (struct rte_udp_hdr*)(((char*)ip_hdr) + ip_hdr_len);

      uint16_t src_port = rte_be_to_cpu_16(udp_hdr->src_port);
      uint16_t dst_port = rte_be_to_cpu_16(udp_hdr->dst_port);

      printf("    L4: UDP Port Src=%u -> Dst=%u\n", src_port, dst_port);
    }
  }
  printf("\n");
}

static void init_port(uint16_t port_id, struct rte_mempool* mbuf_pool) {
  struct rte_eth_conf port_conf = {
      .rxmode = {.max_lro_pkt_size = RTE_ETHER_MAX_LEN}};

  const uint16_t nb_rx_queues = 1;
  const uint16_t nb_tx_queues = 1;

  // Configure the Ethernet device
  int ret =
      rte_eth_dev_configure(port_id, nb_rx_queues, nb_tx_queues, &port_conf);

  if (ret != 0) {
    rte_exit(EXIT_FAILURE, "Can't configure device: err=%d, port=%u\n", ret,
             port_id);
  }

  // Setup RX Queue
  for (uint16_t q = 0; q < nb_rx_queues; q++) {
    const uint16_t nb_rx_desc = 1024;

    ret =
        rte_eth_rx_queue_setup(port_id, q, nb_rx_desc,
                               rte_eth_dev_socket_id(port_id), NULL, mbuf_pool);

    if (ret < 0) {
      rte_exit(EXIT_FAILURE, "Rx queue setup failed: err=%d, port=%u\n", ret,
               port_id);
    }
  }

  // Setup TX Queue
  for (uint16_t q = 0; q < nb_tx_queues; q++) {
    const uint16_t nb_tx_desc = 1024;

    ret = rte_eth_tx_queue_setup(port_id, q, nb_tx_desc,
                                 rte_eth_dev_socket_id(port_id), NULL);

    if (ret < 0) {
      rte_exit(EXIT_FAILURE, "Tx queue setup failed: err=%d, port=%u\n", ret,
               port_id);
    }
  }

  // Start the port
  ret = rte_eth_dev_start(port_id);

  if (ret < 0) {
    rte_exit(EXIT_FAILURE, "rte_eth_dev_start: err=%d, port=%u\n", ret,
             port_id);
  }

  // Make the card listen to all traffic, not just traffic directed to its MAC
  // address.
  ret = rte_eth_promiscuous_enable(port_id);

  if (ret < 0) {
    rte_exit(EXIT_FAILURE, "rte_eth_promiscuous_enable: err=%d, port=%u\n", ret,
             port_id);
  }
}

int main(int argc, char** argv) {
  // Initialize Environment Abstration Layer
  int ret = rte_eal_init(argc, argv);

  if (ret < 0) {
    rte_exit(EXIT_FAILURE, "Invalid EAL arguments\n");
  }

  // Move our arguments forward so it will become the app args now.
  argc -= ret;
  argv += ret;

  uint16_t nb_ports = rte_eth_dev_count_avail();

  if (nb_ports == 0) {
    rte_exit(EXIT_FAILURE, "No Ethernet ports found\n");
  }

  uint16_t port_id = 0;
  if (nb_ports > 1) {
    printf("warn: %u ports detected, but we only use one: port %u", nb_ports,
           port_id);
  }

  const uint32_t POOL_SIZE = 16384;
  const uint32_t CACHE_SIZE = 128;
  struct rte_mempool* mbuf_pool =
      rte_pktmbuf_pool_create("mbuf_pool", POOL_SIZE, CACHE_SIZE, 0,
                              RTE_MBUF_DEFAULT_BUF_SIZE, (int)rte_socket_id());

  if (mbuf_pool == NULL) {
    rte_exit(EXIT_FAILURE, "Cannot init mbuf pool\n");
  }

  init_port(port_id, mbuf_pool);

  printf("\nCore %u polling packets. Press Ctrl+C to exit...\n\n",
         rte_lcore_id());

  while (true) {
    const uint16_t BURST_SIZE = 32;
    struct rte_mbuf* bufs[BURST_SIZE];

    const uint16_t nb_rx = rte_eth_rx_burst(port_id, 0, bufs, BURST_SIZE);

    for (uint16_t i = 0; i < nb_rx; i++) {
      print_packet_info(bufs[i]);
      rte_pktmbuf_free(bufs[i]);
    }
  }

  rte_eal_cleanup();
}
