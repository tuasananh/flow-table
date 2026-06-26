#include "flow_table.h"

#include <asm-generic/errno-base.h>
#include <generic/rte_cycles.h>
#include <generic/rte_spinlock.h>
#include <rte_branch_prediction.h>
#include <rte_build_config.h>
#include <rte_byteorder.h>
#include <rte_ether.h>
#include <rte_hash.h>
#include <rte_hash_crc.h>
#include <rte_ip4.h>
#include <rte_lcore.h>
#include <rte_malloc.h>
#include <rte_mbuf_core.h>
#include <rte_mempool.h>
#include <rte_tcp.h>
#include <rte_udp.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

flow_key_t extract_flow_key_from_mbuf(struct rte_mbuf* m) {
  flow_key_t key;
  // Make it the default key for all types of traffic.
  memset(&key, 0, sizeof(key));

  struct rte_ether_hdr* eth_hdr = rte_pktmbuf_mtod(m, struct rte_ether_hdr*);

  uint16_t ether_type = rte_be_to_cpu_16(eth_hdr->ether_type);

  if (ether_type != RTE_ETHER_TYPE_IPV4) {
    // Other type of traffic, don't really care
    return key;
  }

  struct rte_ipv4_hdr* ip_hdr = (struct rte_ipv4_hdr*)(eth_hdr + 1);

  key.src_ip = ip_hdr->src_addr;
  key.dst_ip = ip_hdr->dst_addr;
  key.protocol = ip_hdr->next_proto_id;

  uint32_t ip_hdr_len = (ip_hdr->version_ihl & RTE_IPV4_HDR_IHL_MASK) * 4;

  if (key.protocol == IPPROTO_TCP) {
    struct rte_tcp_hdr* tcp_hdr =
        (struct rte_tcp_hdr*)(((char*)ip_hdr) + ip_hdr_len);
    key.src_port = tcp_hdr->src_port;
    key.dst_port = tcp_hdr->dst_port;
  } else if (key.protocol == IPPROTO_UDP) {
    struct rte_udp_hdr* udp_hdr =
        (struct rte_udp_hdr*)(((char*)ip_hdr) + ip_hdr_len);
    key.src_port = udp_hdr->src_port;
    key.dst_port = udp_hdr->dst_port;
  }

  return key;
}

#define FLOW_TABLE_SIZE (1 << 20)
#define RCU_RECLAIM_BUFFER_SIZE (1 << 10)
#define MEMPOOL_SIZE (FLOW_TABLE_SIZE + RCU_RECLAIM_BUFFER_SIZE)
#define MEMPOOL_CACHE_SIZE 64
#define FLOW_TIMEOUT_SEC 5

flow_table_t* flow_table_new(int socket_id) {
  flow_table_t* table = rte_zmalloc_socket("flow_table", sizeof(*table),
                                           RTE_CACHE_LINE_SIZE, socket_id);

  if (table == NULL) {
    return NULL;
  }

  // Generate unique names for DPDK resources to avoid collisions
  static _Atomic uint32_t table_id = 0;
  uint32_t id = atomic_fetch_add(&table_id, 1);
  // Strings are copied inside DPDK API so stack allocation is fine
  char hash_name[RTE_HASH_NAMESIZE];
  char pool_name[RTE_MEMPOOL_NAMESIZE];
  (void)snprintf(hash_name, sizeof(hash_name), "flow_hash_%u", id);
  (void)snprintf(pool_name, sizeof(pool_name), "flow_pool_%u", id);

  struct rte_hash_parameters hash_params = {
      .name = hash_name,
      .entries = FLOW_TABLE_SIZE,
      .key_len = sizeof(flow_key_t),
      .hash_func = rte_hash_crc,  // Fast CRC hash
      .hash_func_init_val = 0,
      .socket_id = socket_id,
      .extra_flag = RTE_HASH_EXTRA_FLAGS_RW_CONCURRENCY_LF};

  table->hash_table = rte_hash_create(&hash_params);
  if (table->hash_table == NULL) {
    rte_free(table);
    return NULL;
  }

  // Create flow entry mempool
  table->flow_entry_pool =
      rte_mempool_create(pool_name,
                         MEMPOOL_SIZE,          // Pool size
                         sizeof(flow_entry_t),  // Size of each element
                         MEMPOOL_CACHE_SIZE,
                         0,                       // We have no private data
                         NULL, NULL, NULL, NULL,  // No callbacks,
                         socket_id,
                         0  // No Flags
      );

  if (table->flow_entry_pool == NULL) {
    rte_hash_free(table->hash_table);
    rte_free(table);
    return NULL;
  }

  rte_spinlock_init(&table->write_lock);
  table->timeout_cycles = FLOW_TIMEOUT_SEC * rte_get_tsc_hz();

  atomic_init(&table->active_flows, 0);
  atomic_init(&table->created_flows, 0);
  atomic_init(&table->deleted_flows, 0);
  atomic_init(&table->timeout_flows, 0);

  return table;
}

void flow_table_free(flow_table_t* table) {
  if (table == NULL) {
    return;
  }
  rte_hash_free(table->hash_table);
  rte_mempool_free(table->flow_entry_pool);
  rte_free(table);
}

int flow_table_add(flow_table_t* table, flow_key_t* key, uint8_t worker_id,
                   flow_entry_t** out_entry) {
  // 1. Lockless lookup (LF) first to catch intra-burst duplicates
  void* existing_entry = NULL;
  if (rte_hash_lookup_data(table->hash_table, key, &existing_entry) >= 0) {
    *out_entry = (flow_entry_t*)existing_entry;
    return -EEXIST;
  }

  // 2. Key is truly new: now allocate from the mempool
  flow_entry_t* new_entry;
  int ret = rte_mempool_get(table->flow_entry_pool, (void**)&new_entry);
  if (ret < 0) {
    return ret;
  }

  // 3. Initialize the new flow entry fields
  new_entry->src_ip = key->src_ip;
  new_entry->dst_ip = key->dst_ip;
  new_entry->src_port = key->src_port;
  new_entry->dst_port = key->dst_port;
  new_entry->protocol = key->protocol;
  new_entry->worker_id = worker_id;
  new_entry->state = FLOW_STATE_ACTIVE;
  new_entry->padding = 0;
  new_entry->created_at_tsc = rte_get_tsc_cycles();
  new_entry->last_seen_at_tsc = new_entry->created_at_tsc;
  atomic_init(&new_entry->pkt_count, 0);
  atomic_init(&new_entry->byte_count, 0);

  // 4. Lock only for the actual insertion (to serialize against the aging
  // thread deletes)
  rte_spinlock_lock(&table->write_lock);

  ret = rte_hash_add_key_data(table->hash_table, key, new_entry);
  if (ret < 0) {
    rte_mempool_put(table->flow_entry_pool, new_entry);
    rte_spinlock_unlock(&table->write_lock);
    return ret;
  }

  *out_entry = new_entry;
  atomic_fetch_add_explicit(&table->created_flows, 1, memory_order_relaxed);
  atomic_fetch_add_explicit(&table->active_flows, 1, memory_order_relaxed);

  rte_spinlock_unlock(&table->write_lock);
  return 0;
}
