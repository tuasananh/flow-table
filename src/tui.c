#include "tui.h"

#include <arpa/inet.h>
#include <curses.h>
#include <errno.h>
#include <ncurses.h>
#include <pthread.h>
#include <rte_build_config.h>
#include <rte_cycles.h>
#include <rte_lcore.h>
#include <rte_log.h>
#include <rte_malloc.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "app.h"
#include "flow_table.h"
#include "spi_rules.h"
#include "worker.h"

static const double POINT_ONE_SECONDS = 0.1;
static const double MEGA_MULTIPLIER = 1e-6;
enum { BITS_PER_BYTE = 8 };

static const int REFRESH_RATE_DIVISOR = 10;
static const long TUI_SLEEP_NS = 20000000;

enum {
  TUI_COLOR_TITLE = 1,
  TUI_COLOR_ACTIVE,
  TUI_COLOR_DROPS,
  TUI_COLOR_BORDERS,
  TUI_COLOR_HITS,
  TUI_COLOR_FOOTER
};

// ---------------------------------------------------------------------------
// update_single_throughput
//   Pure function: reads RX/byte counters, updates tui_throughput_t fields.
// ---------------------------------------------------------------------------
static void update_single_throughput(tui_throughput_t* tp, uint64_t curr_rx,
                                     uint64_t curr_bytes) {
  uint64_t curr_tsc = rte_get_tsc_cycles();

  if (tp->last_tsc == 0) {
    tp->last_rx = curr_rx;
    tp->last_bytes = curr_bytes;
    tp->last_tsc = curr_tsc;
    return;
  }

  uint64_t diff_tsc = curr_tsc - tp->last_tsc;
  double elapsed = (double)diff_tsc / (double)rte_get_tsc_hz();

  if (elapsed >= POINT_ONE_SECONDS) {
    tp->current_pps = (curr_rx >= tp->last_rx)
                          ? (double)(curr_rx - tp->last_rx) / elapsed
                          : 0.0;
    tp->current_mbps = (curr_bytes >= tp->last_bytes)
                           ? (double)(curr_bytes - tp->last_bytes) *
                                 BITS_PER_BYTE * MEGA_MULTIPLIER / elapsed
                           : 0.0;
    tp->last_rx = curr_rx;
    tp->last_bytes = curr_bytes;
    tp->last_tsc = curr_tsc;
  }
}

// ---------------------------------------------------------------------------
// update_throughput
//   Aggregates and updates all system and worker throughput rolling statistics.
// ---------------------------------------------------------------------------
static void update_throughput(tui_t* tui, const app_telemetry_t* telemetry) {
  // Update global throughput
  update_single_throughput(&tui->throughput, telemetry->total_rx_packets,
                           telemetry->total_bytes);

  // Update throughput for all active workers
  for (uint16_t i = 0; i < telemetry->num_workers; i++) {
    update_single_throughput(&tui->worker_throughput[i],
                             telemetry->workers[i].stats.received_packets,
                             telemetry->workers[i].stats.total_bytes);
  }
}

// ---------------------------------------------------------------------------
// draw_dashboard
//   Pure rendering function. All state accessed via tui_t*.
// ---------------------------------------------------------------------------
// NOLINTBEGIN(readability-magic-numbers)
static void draw_dashboard(tui_t* tui) {
  int max_y;
  int max_x;
  getmaxyx(stdscr, max_y, max_x);

  werase(stdscr);

  if (max_y < 24 || max_x < 140) {
    attron(COLOR_PAIR(TUI_COLOR_DROPS) | A_BOLD);
    mvprintw(max_y / 2, (max_x - 44) / 2,
             "Terminal too small. Please resize to 140x24!");
    attroff(COLOR_PAIR(TUI_COLOR_DROPS) | A_BOLD);
    wrefresh(stdscr);
    return;
  }

  time_t now = time(NULL);
  long uptime = (long)(now - tui->start_time);
  long hrs = uptime / 3600;
  long mins = (uptime % 3600) / 60;
  long secs = uptime % 60;

  // Retrieve core system metrics via telemetry snapshot
  app_telemetry_t telemetry;
  app_get_telemetry(tui->app, &telemetry);

  uint64_t total_bytes = telemetry.total_bytes;
  uint16_t num_workers = telemetry.num_workers;

  update_throughput(tui, &telemetry);

  // 1. Header (Blue Bar)
  attron(COLOR_PAIR(TUI_COLOR_TITLE) | A_BOLD);
  mvhline(0, 0, ' ', max_x);
  mvprintw(0, 2, "FlowTable REAL-TIME DATA PLANE MONITOR");
  mvprintw(0, max_x - 22, "Uptime: %02ld:%02ld:%02ld", hrs, mins, secs);
  attroff(COLOR_PAIR(TUI_COLOR_TITLE) | A_BOLD);

  // 2. Metrics Summary Box
  attron(COLOR_PAIR(TUI_COLOR_BORDERS));
  box(stdscr, 0, 0);
  attroff(COLOR_PAIR(TUI_COLOR_BORDERS));

  // Column 1: System Stats (Starts at col 4)
  mvprintw(2, 4, "=== SYSTEM ===");
  mvprintw(3, 4, "Rate: ");
  attron(COLOR_PAIR(TUI_COLOR_ACTIVE) | A_BOLD);
  double pps = tui->throughput.current_pps;
  if (pps >= 1000000.0) {
    printw("%.2f Mpps", pps / 1000000.0);
  } else if (pps >= 1000.0) {
    printw("%.2f Kpps", pps / 1000.0);
  } else {
    printw("%.2f pps", pps);
  }
  attroff(COLOR_PAIR(TUI_COLOR_ACTIVE) | A_BOLD);

  mvprintw(4, 4, "Band: ");
  attron(COLOR_PAIR(TUI_COLOR_ACTIVE) | A_BOLD);
  double mbps = tui->throughput.current_mbps;
  if (mbps >= 1000.0) {
    printw("%.2f Gbps", mbps / 1000.0);
  } else {
    printw("%.2f Mbps", mbps);
  }
  attroff(COLOR_PAIR(TUI_COLOR_ACTIVE) | A_BOLD);

  mvprintw(5, 4, "Byte: %-12lu", total_bytes);

  // Column 2: Dispatcher Stats (Starts at col 29)
  mvprintw(2, 29, "=== DISPATCHER ===");
  mvprintw(3, 29, "RX:   %-10lu", telemetry.dispatcher_received_packets);
  mvprintw(4, 29, "TX:   %-10lu", telemetry.dispatcher_routed_packets);
  mvprintw(5, 29, "Drop: ");
  if (telemetry.dispatcher_ring_dropped > 0) {
    attron(COLOR_PAIR(TUI_COLOR_DROPS) | A_BOLD);
    printw("%-10lu", telemetry.dispatcher_ring_dropped);
    attroff(COLOR_PAIR(TUI_COLOR_DROPS) | A_BOLD);
  } else {
    printw("0         ");
  }

  // Column 3: Flow Table Stats (Starts at col 54)
  if (telemetry.flow_table_stats_valid) {
    mvprintw(2, 54, "=== FLOW TABLE ===");
    mvprintw(3, 54, "Active:  %-9lu", telemetry.flow_table_stats.active_flows);
    mvprintw(4, 54, "Created: %-9lu", telemetry.flow_table_stats.created_flows);
    mvprintw(5, 54, "Del/TO:  %lu/%lu",
             telemetry.flow_table_stats.deleted_flows,
             telemetry.flow_table_stats.timeout_flows);
  }

  mvhline(6, 1, ACS_HLINE, max_x - 2);

  // 4. Workers Detail Table
  mvprintw(7, 4, "=== WORKER CORES METRICS ===");
  attron(A_UNDERLINE | A_BOLD);
  mvprintw(8, 2,
           "ID  lcore  PPS        Rx Pkts    Tx Pkts    RuleDrop   TxqDrop    "
           "RingDrop   HTTP       "
           "HTTPS      DNS        TCP        UDP        OTHER");
  attroff(A_UNDERLINE | A_BOLD);

  for (uint16_t i = 0; i < num_workers && i < (uint16_t)(max_y - 18); i++) {
    const worker_stats_t* w_stats = &telemetry.workers[i].stats;

    double w_pps = tui->worker_throughput[i].current_pps;
    char pps_str[16];
    if (w_pps >= 1000000.0) {
      (void)snprintf(pps_str, sizeof(pps_str), "%.2fM", w_pps / 1000000.0);
    } else if (w_pps >= 1000.0) {
      (void)snprintf(pps_str, sizeof(pps_str), "%.2fK", w_pps / 1000.0);
    } else {
      (void)snprintf(pps_str, sizeof(pps_str), "%.1f", w_pps);
    }

    mvprintw(9 + i, 2, "%-3d %-6u %-10s %-10lu %-10lu ",
             telemetry.workers[i].worker_id, telemetry.workers[i].lcore_id,
             pps_str, w_stats->received_packets, w_stats->forwarded_packets);

    if (w_stats->rule_dropped_packets > 0) {
      attron(COLOR_PAIR(TUI_COLOR_DROPS));
      printw("%-10lu ", w_stats->rule_dropped_packets);
      attroff(COLOR_PAIR(TUI_COLOR_DROPS));
    } else {
      printw("0          ");
    }

    if (w_stats->tx_queue_dropped_packets > 0) {
      attron(COLOR_PAIR(TUI_COLOR_DROPS));
      printw("%-10lu ", w_stats->tx_queue_dropped_packets);
      attroff(COLOR_PAIR(TUI_COLOR_DROPS));
    } else {
      printw("0          ");
    }

    if (telemetry.workers[i].ring_dropped_packets > 0) {
      attron(COLOR_PAIR(TUI_COLOR_DROPS));
      printw("%-10lu ", telemetry.workers[i].ring_dropped_packets);
      attroff(COLOR_PAIR(TUI_COLOR_DROPS));
    } else {
      printw("0          ");
    }

    printw("%-10lu %-10lu %-10lu %-10lu %-10lu %-10lu",
           w_stats->traffic[TRAFFIC_HTTP], w_stats->traffic[TRAFFIC_HTTPS],
           w_stats->traffic[TRAFFIC_DNS], w_stats->traffic[TRAFFIC_TCP],
           w_stats->traffic[TRAFFIC_UDP], w_stats->traffic[TRAFFIC_OTHER]);
  }

  // 5. SPI Rule Hits Stats
  int rule_section_y = 10 + num_workers;
  if (rule_section_y < max_y - 4) {
    mvhline(rule_section_y, 1, ACS_HLINE, max_x - 2);
    mvprintw(rule_section_y + 1, 4, "=== SPI FILTERING RULES ===");

    spi_rule_engine_t* engine = telemetry.rule_engine;
    if (engine != NULL) {
      spi_ruleset_t* active =
          atomic_load_explicit(&engine->active_ruleset, memory_order_acquire);
      if (active != NULL && active->num_rules > 0) {
        int rule_cols = 3;
        int rule_width = (max_x - 8) / rule_cols;
        for (uint32_t i = 0;
             i < active->num_rules &&
             (rule_section_y + 2 + (int)(i / rule_cols)) < max_y - 2;
             i++) {
          spi_rule_t* r = &active->rules[i];
          uint64_t hits =
              atomic_load_explicit(&r->hit_count, memory_order_relaxed);
          int rx = 4 + ((int)(i % rule_cols) * rule_width);
          int ry = rule_section_y + 2 + (int)(i / rule_cols);
          mvprintw(ry, rx, "%-12.12s: ", r->name);
          attron(COLOR_PAIR(TUI_COLOR_HITS) | A_BOLD);
          printw("%-8lu", hits);
          attroff(COLOR_PAIR(TUI_COLOR_HITS) | A_BOLD);
        }
      } else {
        mvprintw(rule_section_y + 2, 4, "No active rules loaded.");
      }
    }
  }

  // Reload notification overlay
  if (tui->reload_notif.visible) {
    uint64_t now_tsc = rte_get_tsc_cycles();
    if (now_tsc - tui->reload_notif.shown_at_tsc > 2 * rte_get_tsc_hz()) {
      tui->reload_notif.visible = false;
    } else {
      int msg_y = max_y - 3;
      mvhline(msg_y, 1, ' ', max_x - 2);
      attron(COLOR_PAIR(TUI_COLOR_ACTIVE) | A_BOLD);
      char msg_buf[512];
      const char* rules_path = app_get_rules_filepath(tui->app);
      (void)snprintf(msg_buf, sizeof(msg_buf),
                     ">>> SPI Rules Reloaded Successfully from %s <<<",
                     rules_path ? rules_path : "unknown");
      int msg_len = (int)strlen(msg_buf);
      mvprintw(msg_y, (max_x - msg_len) / 2, "%s", msg_buf);
      attroff(COLOR_PAIR(TUI_COLOR_ACTIVE) | A_BOLD);
    }
  }

  // 6. Footer (Cyan Hotkeys Legend Bar)
  attron(COLOR_PAIR(TUI_COLOR_FOOTER) | A_BOLD);
  mvhline(max_y - 1, 0, ' ', max_x);
  mvprintw(
      max_y - 1, 2,
      "HOTKEYS:  [C] Clear Stats  |  [R] Reload Rules  |  [Q] Graceful Quit");
  attroff(COLOR_PAIR(TUI_COLOR_FOOTER) | A_BOLD);

  wrefresh(stdscr);
}
// NOLINTEND(readability-magic-numbers)

// ---------------------------------------------------------------------------
// handle_key
//   Processes a single keypress. Mutates tui state or fires side effects.
// ---------------------------------------------------------------------------
static void handle_key(tui_t* tui, int ch) {
  switch (ch) {
    case 'q':
    case 'Q':
      atomic_store_explicit(tui->force_quit, 1, memory_order_relaxed);
      break;

    case 'c':
    case 'C':
      app_reset_stats(tui->app);
      memset(&tui->throughput, 0, sizeof(tui->throughput));
      memset(tui->worker_throughput, 0, sizeof(tui->worker_throughput));
      break;

    case 'r':
    case 'R': {
      const char* rules_path = app_get_rules_filepath(tui->app);
      if (rules_path != NULL && app_reload_rules(tui->app, rules_path) == 0) {
        tui->reload_notif.shown_at_tsc = rte_get_tsc_cycles();
        tui->reload_notif.visible = true;
      }
      break;
    }

    default:
      break;
  }
}

// ---------------------------------------------------------------------------
// tui_thread_func
//   Entry point for the ncurses event/render loop.
// ---------------------------------------------------------------------------
static void* tui_thread_func(void* arg) {
  tui_t* tui = (tui_t*)arg;

  rte_thread_register();

  tui->start_time = time(NULL);

  initscr();
  raw();
  noecho();
  keypad(stdscr, TRUE);
  curs_set(0);
  nodelay(stdscr, TRUE);
  start_color();

  init_pair(TUI_COLOR_TITLE, COLOR_WHITE, COLOR_BLUE);    // Title
  init_pair(TUI_COLOR_ACTIVE, COLOR_GREEN, COLOR_BLACK);  // Ok/Active metrics
  init_pair(TUI_COLOR_DROPS, COLOR_RED, COLOR_BLACK);     // Dropped packets
  init_pair(TUI_COLOR_BORDERS, COLOR_CYAN, COLOR_BLACK);  // Borders
  init_pair(TUI_COLOR_HITS, COLOR_YELLOW, COLOR_BLACK);   // Hit counters
  init_pair(TUI_COLOR_FOOTER, COLOR_BLACK, COLOR_CYAN);   // Footer

  int loops = 0;
  while (!atomic_load_explicit(&tui->stop_flag, memory_order_relaxed)) {
    int ch = getch();
    if (ch != ERR) {
      handle_key(tui, ch);
    }

    if (loops % REFRESH_RATE_DIVISOR == 0) {
      draw_dashboard(tui);
    }

    struct timespec req = {.tv_sec = 0, .tv_nsec = TUI_SLEEP_NS};
    while (nanosleep(&req, &req) == -1 && errno == EINTR) {
      // Continue sleeping
    }
    loops++;
  }

  endwin();
  rte_thread_unregister();
  return NULL;
}

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------

tui_t* tui_new(app_t* app, volatile _Atomic sig_atomic_t* force_quit) {
  if (app == NULL || force_quit == NULL) {
    return NULL;
  }

  tui_t* tui = rte_zmalloc_socket("tui", sizeof(tui_t), RTE_CACHE_LINE_SIZE,
                                  (int)rte_socket_id());
  if (tui == NULL) {
    return NULL;
  }

  tui->app = app;
  tui->force_quit = force_quit;
  tui->thread_running = false;
  atomic_store_explicit(&tui->stop_flag, false, memory_order_relaxed);

  return tui;
}

int tui_run(tui_t* tui) {
  if (tui == NULL) {
    return -EINVAL;
  }

  if (tui->thread_running) {
    return -EALREADY;
  }

  const char* log_path = app_get_log_filepath(tui->app);
  if (log_path != NULL) {
    tui->log_file = fopen(log_path, "a+");
    if (tui->log_file != NULL) {
      rte_openlog_stream(tui->log_file);
    }
  }

  atomic_store_explicit(&tui->stop_flag, false, memory_order_relaxed);

  int ret = pthread_create(&tui->thread_id, NULL, tui_thread_func, tui);
  if (ret != 0) {
    if (tui->log_file != NULL) {
      rte_openlog_stream(NULL);
      fclose(tui->log_file);
      tui->log_file = NULL;
    }
    return -ret;
  }

  tui->thread_running = true;
  return 0;
}

void tui_stop(tui_t* tui) {
  if (tui == NULL) {
    return;
  }

  if (!tui->thread_running) {
    return;
  }

  atomic_store_explicit(&tui->stop_flag, true, memory_order_relaxed);
  (void)pthread_join(tui->thread_id, NULL);
  tui->thread_running = false;

  if (tui->log_file != NULL) {
    rte_openlog_stream(NULL);
    fclose(tui->log_file);
    tui->log_file = NULL;
  }
}

void tui_free(tui_t* tui) {
  if (tui == NULL) {
    return;
  }

  tui_stop(tui);
  rte_free(tui);
}
