#include "app.h"

#include <rte_build_config.h>
#include <rte_ethdev.h>
#include <rte_ether.h>
#include <rte_launch.h>
#include <rte_lcore.h>
#include <rte_malloc.h>
#include <rte_mbuf.h>
#include <rte_mbuf_core.h>
#include <rte_mempool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "aging.h"
#include "app_args.h"
#include "dispatcher.h"
#include "flow_table.h"
#include "spi_rules.h"
#include "worker.h"

static int local_init_port(uint16_t port_id, struct rte_mempool* mbuf_pool) {
  struct rte_eth_conf port_conf = {
      .rxmode = {.max_lro_pkt_size = RTE_ETHER_MAX_LEN}};

  const uint16_t nb_rx_queues = 1;
  const uint16_t nb_tx_queues = 1;

  int ret =
      rte_eth_dev_configure(port_id, nb_rx_queues, nb_tx_queues, &port_conf);
  if (ret != 0) {
    return ret;
  }

  // Setup RX Queue
  for (uint16_t q = 0; q < nb_rx_queues; q++) {
    const uint16_t nb_rx_desc = 1024;
    ret =
        rte_eth_rx_queue_setup(port_id, q, nb_rx_desc,
                               rte_eth_dev_socket_id(port_id), NULL, mbuf_pool);
    if (ret < 0) {
      return ret;
    }
  }

  // Setup TX Queue
  for (uint16_t q = 0; q < nb_tx_queues; q++) {
    const uint16_t nb_tx_desc = 1024;
    ret = rte_eth_tx_queue_setup(port_id, q, nb_tx_desc,
                                 rte_eth_dev_socket_id(port_id), NULL);
    if (ret < 0) {
      return ret;
    }
  }

  // Start the port
  ret = rte_eth_dev_start(port_id);
  if (ret < 0) {
    return ret;
  }

  // Enable promiscuous mode
  ret = rte_eth_promiscuous_enable(port_id);
  if (ret < 0) {
    return ret;
  }

  return 0;
}

app_t* app_create(const app_args_t* args, uint16_t port_id) {
  int socket_id = (int)rte_socket_id();

  app_t* app =
      rte_zmalloc_socket("app", sizeof(app_t), RTE_CACHE_LINE_SIZE, socket_id);
  if (app == NULL) {
    return NULL;
  }

  app->port_id = port_id;

  // Create mbuf pool
  const uint32_t POOL_SIZE = 16384;
  const uint32_t CACHE_SIZE = 128;
  app->mbuf_pool =
      rte_pktmbuf_pool_create("mbuf_pool", POOL_SIZE, CACHE_SIZE, 0,
                              RTE_MBUF_DEFAULT_BUF_SIZE, socket_id);
  if (app->mbuf_pool == NULL) {
    rte_free(app);
    return NULL;
  }

  // Initialize Ethernet Port
  if (local_init_port(port_id, app->mbuf_pool) < 0) {
    rte_mempool_free(app->mbuf_pool);
    rte_free(app);
    return NULL;
  }

  // Create Flow Table
  app->flow_table = flow_table_new(socket_id, args->flow_timeout_seconds);
  if (app->flow_table == NULL) {
    app_free(app, 0);
    return NULL;
  }

  // Create SPI Rules Engine
  app->rule_engine = spi_rule_engine_new();
  if (app->rule_engine == NULL) {
    app_free(app, 0);
    return NULL;
  }
  if (spi_rule_engine_load_rules(app->rule_engine, "rules.cfg") < 0) {
    printf(
        "Warning: Cannot load rules.cfg. SPI filtering will be bypass-only.\n");
  } else {
    printf("Loaded SPI rules from rules.cfg successfully.\n");
  }

  // Initialize Worker Groups
  uint16_t num_workers_to_init = args->num_workers;
  if (worker_group_init(app->workers, app->worker_rings, &num_workers_to_init,
                        app->flow_table, app->rule_engine, port_id) < 0) {
    app_free(app, num_workers_to_init);
    return NULL;
  }

  // Create Dispatcher
  unsigned int dispatcher_rcu_thread_id = num_workers_to_init;
  app->dispatcher =
      dispatcher_new(app->flow_table, app->worker_rings, num_workers_to_init,
                     port_id, socket_id, dispatcher_rcu_thread_id);
  if (app->dispatcher == NULL) {
    app_free(app, num_workers_to_init);
    return NULL;
  }

  return app;
}

int app_start(app_t* app, uint16_t num_workers) {
  if (app == NULL) {
    return -EINVAL;
  }

  // Launch workers
  for (uint16_t i = 0; i < num_workers; i++) {
    int ret = rte_eal_remote_launch(worker_process_loop, app->workers[i],
                                    app->workers[i]->lcore_id);
    if (ret < 0) {
      return ret;
    }
    printf("Worker %u launched on lcore %u\n", i, app->workers[i]->lcore_id);
  }

  // Start aging thread
  if (aging_thread_start(app->flow_table) != 0) {
    return -EFAULT;
  }

  return 0;
}

void app_stop(app_t* app, uint16_t num_workers) {
  if (app == NULL) {
    return;
  }

  // Stop flow aging thread
  aging_thread_stop();

  // Stop worker threads
  worker_group_shutdown(app->workers, num_workers);

  // Wait for worker threads to complete
  rte_eal_mp_wait_lcore();
}

void app_free(app_t* app, uint16_t num_workers) {
  if (app == NULL) {
    return;
  }

  // Stop and close ethernet port first to release descriptors and halt drivers
  (void)rte_eth_dev_stop(app->port_id);
  (void)rte_eth_dev_close(app->port_id);

  // Free dispatcher
  if (app->dispatcher != NULL) {
    dispatcher_free(app->dispatcher);
  }

  // Free workers
  for (uint16_t i = 0; i < num_workers; i++) {
    if (app->workers[i] != NULL) {
      worker_free(app->workers[i]);
    }
  }

  // Free flow table
  if (app->flow_table != NULL) {
    flow_table_free(app->flow_table);
  }

  // Free rule engine
  if (app->rule_engine != NULL) {
    spi_rule_engine_free(app->rule_engine);
  }

  // Print mempool availability before freeing it
  if (app->mbuf_pool != NULL) {
    unsigned int avail = rte_mempool_avail_count(app->mbuf_pool);
    printf("Mempool availability on exit: %u / %u (in-use: %u)\n", avail,
           app->mbuf_pool->size, app->mbuf_pool->size - avail);
    rte_mempool_free(app->mbuf_pool);
  }

  // Dump DPDK malloc stats to verify EAL heap cleanup
  printf("\n--- DPDK Heap Stats on Exit ---\n");
  rte_malloc_dump_stats(stdout, NULL);
  printf("--------------------------------\n");

  rte_free(app);
}
