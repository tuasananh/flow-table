#include "utils.h"

#include <rte_ethdev.h>
#include <rte_ether.h>
#include <rte_mempool.h>
#include <stdint.h>
#include <stdio.h>

int init_port(uint16_t port_id, struct rte_mempool* mbuf_pool) {
  struct rte_eth_conf port_conf = {
      .rxmode = {.max_lro_pkt_size = RTE_ETHER_MAX_LEN}};

  const uint16_t nb_rx_queues = 1;
  const uint16_t nb_tx_queues = 1;

  int ret =
      rte_eth_dev_configure(port_id, nb_rx_queues, nb_tx_queues, &port_conf);
  if (ret != 0) {
    return ret;
  }

  for (uint16_t q = 0; q < nb_rx_queues; q++) {
    const uint16_t nb_rx_desc = 1024;
    ret =
        rte_eth_rx_queue_setup(port_id, q, nb_rx_desc,
                               rte_eth_dev_socket_id(port_id), NULL, mbuf_pool);
    if (ret < 0) {
      return ret;
    }
  }

  for (uint16_t q = 0; q < nb_tx_queues; q++) {
    const uint16_t nb_tx_desc = 1024;
    ret = rte_eth_tx_queue_setup(port_id, q, nb_tx_desc,
                                 rte_eth_dev_socket_id(port_id), NULL);
    if (ret < 0) {
      return ret;
    }
  }

  ret = rte_eth_dev_start(port_id);
  if (ret < 0) {
    return ret;
  }

  ret = rte_eth_promiscuous_enable(port_id);
  if (ret < 0) {
    return ret;
  }

  return 0;
}

const char* format_human_readable(char* buf, size_t size, uint64_t val) {
  if (buf == NULL || size == 0) {
    return "";
  }
  enum {
    TRILLION = 1000000000000ULL,
    BILLION = 1000000000ULL,
    MILLION = 1000000ULL,
    THOUSAND = 1000ULL
  };
  if (val >= TRILLION) {
    (void)snprintf(buf, size, "%.2fT", (double)val / TRILLION);
  } else if (val >= BILLION) {
    (void)snprintf(buf, size, "%.2fB", (double)val / BILLION);
  } else if (val >= MILLION) {
    (void)snprintf(buf, size, "%.2fM", (double)val / MILLION);
  } else if (val >= THOUSAND) {
    (void)snprintf(buf, size, "%.2fK", (double)val / THOUSAND);
  } else {
    (void)snprintf(buf, size, "%lu", val);
  }
  return buf;
}
