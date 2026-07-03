#include "utils.h"

#include <rte_ethdev.h>
#include <rte_ether.h>
#include <rte_mempool.h>
#include <stdint.h>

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
