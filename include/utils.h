#ifndef UTILS_H
#define UTILS_H

#include <rte_mempool.h>
#include <stddef.h>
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

/**
 * @brief Format a large integer count into a human-readable string with suffix.
 *
 * @param buf      Destination buffer.
 * @param size     Size of destination buffer.
 * @param val      The number value to format.
 * @return Buffer pointer containing formatted string.
 */
const char* format_human_readable(char* buf, size_t size, uint64_t val);

#endif /* UTILS_H */
