#include <rte_mbuf_core.h>
#include <stdint.h>

typedef struct flow_key_t {
  rte_be32_t src_ip;
  rte_be32_t dst_ip;
  rte_be16_t src_port;
  rte_be16_t dst_port;
  uint8_t protocol;
  uint8_t padding[3]; // Padding to make it exactly 16 bytes
} flow_key_t;

flow_key_t extract_flow_key_from_mbuf(struct rte_mbuf *m);
