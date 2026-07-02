#include <rte_common.h>
#include <rte_eal.h>
#include <rte_lcore.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>

#include "app.h"

static volatile _Atomic sig_atomic_t force_quit = 0;

static void handle_signal(int sig) {
  if (sig == SIGINT || sig == SIGTERM) {
    atomic_store_explicit(&force_quit, 1, memory_order_relaxed);
  }
}

int main(int argc, char** argv) {
  // Initialize DPDK Environment
  int ret = rte_eal_init(argc, argv);
  if (ret < 0) {
    rte_exit(EXIT_FAILURE, "Invalid EAL arguments\n");
  }

  argc -= ret;
  argv += ret;

  app_t* app = app_create(argc, argv, &force_quit);

  // Register Signal Handlers
  (void)signal(SIGINT, handle_signal);
  (void)signal(SIGTERM, handle_signal);

  // Run — blocks for the full application lifetime, tears down all threads
  // internally before returning.
  app_run(app);

  // Print telemetry metrics
  app_print_telemetry(app);

  // Cleanup resources
  app_free(app);
  rte_eal_cleanup();

  printf("Application exited gracefully.\n");
  return 0;
}
