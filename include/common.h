#ifndef COMMON_H
#define COMMON_H

/**
 * @enum anonymous_enum
 * @brief Global configuration constants for the FlowTable application.
 */
enum {
  /** Maximum number of worker threads supported by the system */
  MAX_WORKERS = 64,
  /** Maximum allowable flow timeout in seconds */
  MAX_TIMEOUT_SEC = 3600,
  /** Default number of worker threads if not specified */
  DEFAULT_WORKERS = 4,
  /** Default flow inactivity timeout in seconds */
  DEFAULT_TIMEOUT_SEC = 5,
  /** Default capacity of the flow table */
  DEFAULT_FLOW_CAPACITY = (1 << 20),
  /** Minimum capacity of the flow table */
  MIN_FLOW_CAPACITY = 1024,
  /** Maximum capacity of the flow table */
  MAX_FLOW_CAPACITY = 16777216,
  /** Minimum size of EAL packet buffer mempool */
  MIN_POOL_SIZE = 1024,
  /** Maximum size of EAL packet buffer mempool */
  MAX_POOL_SIZE = 16777216,
  /** Maximum per-lcore mempool cache size */
  MAX_CACHE_SIZE = 512,
  /** Default size of EAL packet buffer mempool */
  DEFAULT_POOL_SIZE = 262144,
  /** Default per-lcore mempool cache size */
  DEFAULT_CACHE_SIZE = 128,
  /** Size of the RCU buffer used for safe lock-free memory freeing */
  RCU_RECLAIM_BUFFER_SIZE = (1 << 10),
  /** Per-lcore cache size for flow entry mempool allocations */
  MEMPOOL_CACHE_SIZE = 64,
  /** Number of packets processed in a single RX/TX burst */
  BURST_SIZE = 32,
  /** Default size of worker ring buffer */
  DEFAULT_RING_SIZE = 4096,
  /** Minimum size of worker ring buffer */
  MIN_RING_SIZE = 1024,
  /** Minimum size of worker ring buffer */
  MAX_RING_SIZE = 1048576,
  /** Minimum aging chunks */
  MIN_AGING_CHUNKS = 1,
  /** Maximum aging chunks */
  MAX_AGING_CHUNKS = 1024,
  /** Default aging chunks */
  DEFAULT_AGING_CHUNKS = 64,
  /** Max SPI Rule name length */
  MAX_RULE_NAME_LENGTH = 64,
  /** Max rule file name length */
  MAX_FILE_NAME_LENGTH = 255
};

#define DEFAULT_RULES_FILE "rules.cfg"
#define DEFAULT_LOG_FILE "flowtable.log"

#endif /* COMMON_H */
