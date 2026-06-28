#include "aging.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <time.h>
#include <unistd.h>

#include "flow_table.h"

static pthread_t aging_thread_id;
static atomic_bool stop_aging = false;

static void* aging_thread_func(void* arg) {
  flow_table_t* table = (flow_table_t*)arg;
  struct timespec ts = {.tv_sec = 1, .tv_nsec = 0};

  while (!atomic_load_explicit(&stop_aging, memory_order_relaxed)) {
    (void)nanosleep(&ts, NULL);
    flow_table_aging_cleanup(table);
  }

  return NULL;
}

int aging_thread_start(flow_table_t* table) {
  if (table == NULL) {
    return -1;
  }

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
