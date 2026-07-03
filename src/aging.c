#include "aging.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <time.h>

#include "common.h"
#include "flow_table.h"

static pthread_t aging_thread_id;
static atomic_bool stop_aging = false;
static uint32_t aging_num_chunks = DEFAULT_AGING_CHUNKS;

#include <rte_lcore.h>

static void* aging_thread_func(void* arg) {
  // Register this user thread with DPDK EAL to obtain a valid lcore ID.
  // This is critical because DPDK libraries (like rte_hash and rte_mempool)
  // utilize lcore-specific Thread Local Storage (TLS) variables.
  // Unregistered threads (lcore_id = LCORE_ID_ANY) will trigger out-of-bounds
  // array access and segfault inside hash/mempool operations.
  rte_thread_register();

  flow_table_t* table = (flow_table_t*)arg;
  const long one_second_as_nanoseconds = 1000000000;
  const long sleep_nanoseconds = one_second_as_nanoseconds / aging_num_chunks;
  struct timespec ts = {.tv_sec = 0, .tv_nsec = sleep_nanoseconds};
  uint32_t next_index = 0;
  const uint32_t chunk_size = table->capacity / aging_num_chunks;

  while (!atomic_load_explicit(&stop_aging, memory_order_relaxed)) {
    (void)nanosleep(&ts, NULL);
    flow_table_aging_cleanup_chunk(table, &next_index, chunk_size);
  }

  rte_thread_unregister();
  return NULL;
}

int aging_thread_start(flow_table_t* table, uint32_t num_chunks) {
  if (table == NULL || num_chunks == 0) {
    return -1;
  }

  aging_num_chunks = num_chunks;
  atomic_store_explicit(&stop_aging, false, memory_order_relaxed);

  if (pthread_create(&aging_thread_id, NULL, aging_thread_func, table) != 0) {
    return -1;
  }

  return 0;
}

void aging_thread_stop(void) {
  atomic_store_explicit(&stop_aging, true, memory_order_relaxed);
  (void)pthread_join(aging_thread_id, NULL);
}
