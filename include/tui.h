#ifndef TUI_H
#define TUI_H

#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <time.h>

#include "app.h"
#include "common.h"

/**
 * @brief Rolling state for PPS / Mbps throughput calculation.
 */
typedef struct tui_throughput {
  uint64_t last_rx;
  uint64_t last_bytes;
  uint64_t last_tsc;
  double current_pps;
  double current_mbps;
} tui_throughput_t;

/**
 * @brief Transient state for the reload-success notification overlay.
 */
typedef struct tui_notification {
  uint64_t shown_at_tsc;
  bool visible;
} tui_notification_t;

/**
 * @brief TUI context. Owns the ncurses thread and all associated state.
 *
 * Allocated and initialized by tui_new(). Caller is responsible for lifetime.
 */
typedef struct tui {
  /* Thread lifecycle */
  pthread_t thread_id;
  atomic_bool stop_flag;

  /* External references (not owned by this struct) */
  app_t* app;
  volatile _Atomic sig_atomic_t* force_quit;
  time_t start_time;

  /* Grouped sub-states */
  tui_throughput_t throughput;
  tui_throughput_t worker_throughput[MAX_WORKERS];
  tui_notification_t reload_notif;
} tui_t;

/**
 * @brief Allocate, initialize, and start the ncurses TUI dashboard thread.
 *
 * Spawns a background thread that periodically refreshes the terminal screen
 * with system statistics and handles interactive keyboard inputs.
 *
 * @param app        Pointer to the application context.
 * @param force_quit Pointer to the volatile atomic shutdown flag.
 * @return Pointer to the allocated tui context, or NULL on failure.
 */
tui_t* tui_new(app_t* app, volatile _Atomic sig_atomic_t* force_quit);

/**
 * @brief Stop the TUI thread, restore terminal settings, and free the context.
 *
 * Signals the thread to stop, joins it, then frees the tui_t allocation.
 *
 * @param tui Pointer to the tui context returned by tui_new().
 */
void tui_free(tui_t* tui);

#endif /* TUI_H */
