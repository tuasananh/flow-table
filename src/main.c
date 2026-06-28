#include <rte_common.h>
#include <rte_eal.h>
#include <rte_lcore.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>

#include "app.h"
#include "app_args.h"
#include "dispatcher.h"
#include "telemetry.h"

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

  // Parse Application Arguments
  app_args_t app_args;
  if (parse_app_args(argc - ret, argv + ret, &app_args) < 0) {
    rte_exit(EXIT_FAILURE, "Invalid application arguments\n");
  }

  // Register Signal Handlers
  force_quit = 0;
  (void)signal(SIGINT, handle_signal);
  (void)signal(SIGTERM, handle_signal);

  // Create Pipeline Context
  app_t* app = app_create(&app_args, 0);
  if (app == NULL) {
    rte_exit(EXIT_FAILURE, "Application setup failed\n");
  }

  // Start Workers and Threads
  if (app_start(app, app_args.num_workers) < 0) {
    app_free(app, app_args.num_workers);
    rte_exit(EXIT_FAILURE, "Application startup failed\n");
  }

  printf("Dispatcher running on Main Core %u. Press Ctrl+C to exit...\n",
         rte_get_main_lcore());

  // Run Core Dispatcher Loop
  dispatcher_loop(app->dispatcher, &force_quit);

  // Stop execution
  app_stop(app, app_args.num_workers);

  // Print telemetry metrics
  print_telemetry(&app->dispatcher->stats, app->workers, app_args.num_workers,
                  app->flow_table, app->rule_engine);

  // Cleanup resources
  app_free(app, app_args.num_workers);
  rte_eal_cleanup();

  printf("Application exited gracefully.\n");
  return 0;
}
