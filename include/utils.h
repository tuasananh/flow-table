#ifndef UTILS_H
#define UTILS_H

#include <rte_mempool.h>
#include <stdint.h>

/**
 * @brief Initialize a DPDK Ethernet port.
 *
 * Configures the port, sets up RX/TX queues, starts the device,
 * and enables promiscuous mode.
 *
 * @param port_id   Ethernet port identifier.
 * @param mbuf_pool Mempool for RX packets.
 * @return 0 on success, negative error code on failure.
 */
int init_port(uint16_t port_id, struct rte_mempool* mbuf_pool);

#endif /* UTILS_H */
