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
#include "app_args.h"
#include "common.h"
#include "flow_table.h"
#include "spi_rules.h"
#include "utils.h"
#include "worker.h"

struct tui {
  /* Thread lifecycle */
  pthread_t thread_id;
  atomic_bool stop_flag;
  bool thread_running;

  /* External references (not owned by this struct) */
  app_t* app;
  volatile _Atomic sig_atomic_t* force_quit;
  time_t start_time;

  /* Grouped sub-states */
  tui_throughput_t throughput;
  tui_throughput_t worker_throughput[MAX_WORKERS];
  tui_notification_t reload_notif;
  /* File pointer for redirected DPDK logs during TUI run */
  FILE* log_file;
};

static const double POINT_ONE_SECONDS = 0.1;
static const double MEGA_MULTIPLIER = 1e-6;
enum { BITS_PER_BYTE = 8 };

static const int REFRESH_RATE_DIVISOR = 10;
static const long TUI_SLEEP_NS = 20000000;

static const int TUI_MIN_HEIGHT = 24;
static const int TUI_MIN_WIDTH = 140;
static const int TUI_SMALL_MSG_LEN = 44;
static const int TUI_UPTIME_OFFSET = 22;

static const int TUI_COL_SYSTEM = 4;
static const int TUI_COL_DISPATCHER = 29;
static const int TUI_COL_FLOW_TABLE = 54;

static const int TUI_ROW_STATS_TITLE = 2;
static const int TUI_ROW_STATS_L1 = 3;
static const int TUI_ROW_STATS_L2 = 4;
static const int TUI_ROW_STATS_L3 = 5;

static const int TUI_ROW_CONFIG_HLINE1 = 6;
static const int TUI_ROW_CONFIG_VALS1 = 7;
static const int TUI_ROW_CONFIG_VALS2 = 8;
static const int TUI_ROW_CONFIG_HLINE2 = 9;

static const int TUI_ROW_WORKERS_TITLE = 10;

static const int TUI_COL_WORKERS_TITLE_MARGIN = 4;
static const int TUI_COL_WORKERS_DATA_MARGIN = 2;

static const int TUI_WORKER_ID_WIDTH = 4;
static const int TUI_WORKER_LCORE_WIDTH = 6;
static const int TUI_WORKER_PPS_WIDTH = 18;
static const int TUI_WORKER_COL_WIDTH = 18;

static const int TUI_ROW_BOTTOM_MARGIN = 2;
static const int TUI_ROW_PROTOCOL_MIN_SPACE = 4;

static const int TUI_RULES_COLS = 2;
static const int TUI_RULE_NAME_MAX_LEN = 36;
static const int TUI_RULES_MARGIN = 8;
static const int TUI_RULES_X_OFFSET = 4;
static const int TUI_RULES_MIN_Y_PADDING = 4;
static const int TUI_RELOAD_NOTIF_DURATION_SEC = 2;
static const int TUI_RELOAD_NOTIF_Y_OFFSET = 3;
static const int TUI_FOOTER_Y_OFFSET = 1;
static const int TUI_VAL_BUF_LEN = 32;
static const int TUI_MSG_BUF_LEN = 512;
static const int TUI_PPS_STR_LEN = 24;
static const int TUI_COL_CONFIG_DATA_OFFSET = 10;
static const double TUI_MILLION = 1000000.0;
static const double TUI_THOUSAND = 1000.0;

enum {
  TUI_COLOR_TITLE = 1,
  TUI_COLOR_ACTIVE,
  TUI_COLOR_DROPS,
  TUI_COLOR_BORDERS,
  TUI_COLOR_HITS,
  TUI_COLOR_FOOTER
};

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

static bool check_terminal_size(int max_y, int max_x) {
  if (max_y < TUI_MIN_HEIGHT || max_x < TUI_MIN_WIDTH) {
    attron(COLOR_PAIR(TUI_COLOR_DROPS) | A_BOLD);
    mvprintw(max_y / 2, (max_x - TUI_SMALL_MSG_LEN) / 2,
             "Terminal too small. Please resize to 140x24!");
    attroff(COLOR_PAIR(TUI_COLOR_DROPS) | A_BOLD);
    wrefresh(stdscr);
    return false;
  }
  return true;
}

static void draw_header(int max_x, long uptime) {
  enum { SECONDS_IN_ONE_HOUR = 3600, SECONDS_IN_ONE_MINUTE };
  long hrs = uptime / SECONDS_IN_ONE_HOUR;
  long mins = (uptime % SECONDS_IN_ONE_HOUR) / SECONDS_IN_ONE_MINUTE;
  long secs = uptime % SECONDS_IN_ONE_MINUTE;

  attron(COLOR_PAIR(TUI_COLOR_TITLE) | A_BOLD);
  mvhline(0, 0, ' ', max_x);
  mvprintw(0, 2, "Flow Table Management");
  mvprintw(0, max_x - TUI_UPTIME_OFFSET, "Uptime: %02ld:%02ld:%02ld", hrs, mins,
           secs);
  attroff(COLOR_PAIR(TUI_COLOR_TITLE) | A_BOLD);
}

static const char* format_tui_value(char* buf, size_t size, uint64_t val,
                                    bool hr) {
  if (hr) {
    return format_human_readable(buf, size, val);
  }
  (void)snprintf(buf, size, "%lu", val);
  return buf;
}

static void draw_system_stats(const tui_throughput_t* throughput,
                              uint64_t total_bytes, bool hr) {
  attron(COLOR_PAIR(TUI_COLOR_BORDERS) | A_BOLD);
  mvprintw(TUI_ROW_STATS_TITLE, TUI_COL_SYSTEM, "[ SYSTEM ]");
  attroff(COLOR_PAIR(TUI_COLOR_BORDERS) | A_BOLD);
  mvprintw(TUI_ROW_STATS_L1, TUI_COL_SYSTEM, "Rate: ");
  attron(COLOR_PAIR(TUI_COLOR_ACTIVE) | A_BOLD);
  double pps = throughput->current_pps;
  if (pps >= TUI_MILLION) {
    printw("%.2f Mpps", pps / TUI_MILLION);
  } else if (pps >= TUI_THOUSAND) {
    printw("%.2f Kpps", pps / TUI_THOUSAND);
  } else {
    printw("%.2f pps", pps);
  }
  attroff(COLOR_PAIR(TUI_COLOR_ACTIVE) | A_BOLD);

  mvprintw(TUI_ROW_STATS_L2, TUI_COL_SYSTEM, "Band: ");
  attron(COLOR_PAIR(TUI_COLOR_ACTIVE) | A_BOLD);
  double mbps = throughput->current_mbps;
  if (mbps >= TUI_THOUSAND) {
    printw("%.2f Gbps", mbps / TUI_THOUSAND);
  } else {
    printw("%.2f Mbps", mbps);
  }
  attroff(COLOR_PAIR(TUI_COLOR_ACTIVE) | A_BOLD);

  char byte_buf[TUI_VAL_BUF_LEN];
  mvprintw(TUI_ROW_STATS_L3, TUI_COL_SYSTEM, "Byte: %-12s",
           format_tui_value(byte_buf, sizeof(byte_buf), total_bytes, hr));
}

static void draw_dispatcher_stats(const app_telemetry_t* telemetry, bool hr) {
  attron(COLOR_PAIR(TUI_COLOR_BORDERS) | A_BOLD);
  mvprintw(TUI_ROW_STATS_TITLE, TUI_COL_DISPATCHER, "[ DISPATCHER ]");
  attroff(COLOR_PAIR(TUI_COLOR_BORDERS) | A_BOLD);

  char rx_buf[TUI_VAL_BUF_LEN];
  mvprintw(TUI_ROW_STATS_L1, TUI_COL_DISPATCHER, "RX:   %-10s",
           format_tui_value(rx_buf, sizeof(rx_buf),
                            telemetry->dispatcher_received_packets, hr));

  char tx_buf[TUI_VAL_BUF_LEN];
  mvprintw(TUI_ROW_STATS_L2, TUI_COL_DISPATCHER, "TX:   %-10s",
           format_tui_value(tx_buf, sizeof(tx_buf),
                            telemetry->dispatcher_routed_packets, hr));

  char drop_buf[TUI_VAL_BUF_LEN];
  mvprintw(TUI_ROW_STATS_L3, TUI_COL_DISPATCHER, "Drop: ");
  if (telemetry->dispatcher_ring_dropped > 0) {
    attron(COLOR_PAIR(TUI_COLOR_DROPS) | A_BOLD);
    printw("%-10s", format_tui_value(drop_buf, sizeof(drop_buf),
                                     telemetry->dispatcher_ring_dropped, hr));
    attroff(COLOR_PAIR(TUI_COLOR_DROPS) | A_BOLD);
  } else {
    printw("0         ");
  }
}

static void draw_flow_table_stats(const app_telemetry_t* telemetry, bool hr) {
  if (telemetry->flow_table_stats_valid) {
    attron(COLOR_PAIR(TUI_COLOR_BORDERS) | A_BOLD);
    mvprintw(TUI_ROW_STATS_TITLE, TUI_COL_FLOW_TABLE, "[ FLOW TABLE ]");
    attroff(COLOR_PAIR(TUI_COLOR_BORDERS) | A_BOLD);

    char act_buf[TUI_VAL_BUF_LEN];
    mvprintw(TUI_ROW_STATS_L1, TUI_COL_FLOW_TABLE, "Active:  %-9s",
             format_tui_value(act_buf, sizeof(act_buf),
                              telemetry->flow_table_stats.active_flows, hr));

    char cre_buf[TUI_VAL_BUF_LEN];
    mvprintw(TUI_ROW_STATS_L2, TUI_COL_FLOW_TABLE, "Created: %-9s",
             format_tui_value(cre_buf, sizeof(cre_buf),
                              telemetry->flow_table_stats.created_flows, hr));

    char del_buf[TUI_VAL_BUF_LEN];
    char to_buf[TUI_VAL_BUF_LEN];
    mvprintw(TUI_ROW_STATS_L3, TUI_COL_FLOW_TABLE, "Del/TO:  %s/%s",
             format_tui_value(del_buf, sizeof(del_buf),
                              telemetry->flow_table_stats.deleted_flows, hr),
             format_tui_value(to_buf, sizeof(to_buf),
                              telemetry->flow_table_stats.timeout_flows, hr));
  }
}

static void draw_config_section(int max_x, const app_t* app) {
  const app_args_t* args = app_get_args(app);
  if (args != NULL) {
    mvhline(TUI_ROW_CONFIG_HLINE1, 1, ACS_HLINE, max_x - 2);
    attron(COLOR_PAIR(TUI_COLOR_BORDERS));
    mvprintw(TUI_ROW_CONFIG_VALS1, 2, "CONFIG:");
    attroff(COLOR_PAIR(TUI_COLOR_BORDERS));
    mvprintw(TUI_ROW_CONFIG_VALS1, TUI_COL_CONFIG_DATA_OFFSET,
             "port=%u  workers=%u  timeout=%lus  "
             "capacity=%u  ring=%u  pool=%u  cache=%u  "
             "aging-chunks=%u",
             args->port_id, args->num_workers, args->flow_timeout_seconds,
             args->flow_capacity, args->ring_size, args->pool_size,
             args->cache_size, args->aging_chunks);
    mvprintw(TUI_ROW_CONFIG_VALS2, TUI_COL_CONFIG_DATA_OFFSET,
             "rules=%.60s  log=%.60s",
             args->rules_filepath[0] ? args->rules_filepath : "(none)",
             (int)args->log_to_file ? args->log_filepath : "(stderr)");
  }
}

static int draw_workers_table(int max_y, const app_telemetry_t* telemetry,
                              const tui_throughput_t* worker_throughput,
                              bool hr) {
  int y = TUI_ROW_WORKERS_TITLE;

  // Table 1: Stats
  attron(COLOR_PAIR(TUI_COLOR_BORDERS) | A_BOLD);
  mvprintw(y++, TUI_COL_WORKERS_TITLE_MARGIN, "[ WORKER CORES STATS ]");
  attroff(COLOR_PAIR(TUI_COLOR_BORDERS) | A_BOLD);
  attron(A_UNDERLINE | A_BOLD);
  mvprintw(y++, TUI_COL_WORKERS_DATA_MARGIN,
           "ID   lcore  PPS                Rx Pkts            Tx Pkts          "
           "  RuleDrop           TxqDrop            RingDrop");
  attroff(A_UNDERLINE | A_BOLD);

  for (uint16_t i = 0;
       i < telemetry->num_workers && y < max_y - TUI_ROW_BOTTOM_MARGIN; i++) {
    const worker_stats_t* w_stats = &telemetry->workers[i].stats;

    double w_pps = worker_throughput[i].current_pps;
    char pps_str[TUI_PPS_STR_LEN];
    if (w_pps >= TUI_MILLION) {
      (void)snprintf(pps_str, sizeof(pps_str), "%.2fM", w_pps / TUI_MILLION);
    } else if (w_pps >= TUI_THOUSAND) {
      (void)snprintf(pps_str, sizeof(pps_str), "%.2fK", w_pps / TUI_THOUSAND);
    } else {
      (void)snprintf(pps_str, sizeof(pps_str), "%.1f", w_pps);
    }

    char rx_buf[TUI_VAL_BUF_LEN];
    char tx_buf[TUI_VAL_BUF_LEN];
    mvprintw(
        y++, TUI_COL_WORKERS_DATA_MARGIN, "%-*d %-*u %-*s %-*s %-*s ",
        TUI_WORKER_ID_WIDTH, telemetry->workers[i].worker_id,
        TUI_WORKER_LCORE_WIDTH, telemetry->workers[i].lcore_id,
        TUI_WORKER_PPS_WIDTH, pps_str, TUI_WORKER_COL_WIDTH,
        format_tui_value(rx_buf, sizeof(rx_buf), w_stats->received_packets, hr),
        TUI_WORKER_COL_WIDTH,
        format_tui_value(tx_buf, sizeof(tx_buf), w_stats->forwarded_packets,
                         hr));

    char drop_buf[TUI_VAL_BUF_LEN];
    if (w_stats->rule_dropped_packets > 0) {
      attron(COLOR_PAIR(TUI_COLOR_DROPS));
      printw("%-*s ", TUI_WORKER_COL_WIDTH,
             format_tui_value(drop_buf, sizeof(drop_buf),
                              w_stats->rule_dropped_packets, hr));
      attroff(COLOR_PAIR(TUI_COLOR_DROPS));
    } else {
      printw("%-*s ", TUI_WORKER_COL_WIDTH, "0");
    }

    if (w_stats->tx_queue_dropped_packets > 0) {
      attron(COLOR_PAIR(TUI_COLOR_DROPS));
      printw("%-*s ", TUI_WORKER_COL_WIDTH,
             format_tui_value(drop_buf, sizeof(drop_buf),
                              w_stats->tx_queue_dropped_packets, hr));
      attroff(COLOR_PAIR(TUI_COLOR_DROPS));
    } else {
      printw("%-*s ", TUI_WORKER_COL_WIDTH, "0");
    }

    if (telemetry->workers[i].ring_dropped_packets > 0) {
      attron(COLOR_PAIR(TUI_COLOR_DROPS));
      printw("%-*s", TUI_WORKER_COL_WIDTH,
             format_tui_value(drop_buf, sizeof(drop_buf),
                              telemetry->workers[i].ring_dropped_packets, hr));
      attroff(COLOR_PAIR(TUI_COLOR_DROPS));
    } else {
      printw("%-*s", TUI_WORKER_COL_WIDTH, "0");
    }
  }

  if (y < max_y - TUI_ROW_PROTOCOL_MIN_SPACE) {
    y++;
  }

  // Table 2: Protocols
  if (y < max_y - TUI_ROW_BOTTOM_MARGIN) {
    attron(COLOR_PAIR(TUI_COLOR_BORDERS) | A_BOLD);
    mvprintw(y++, TUI_COL_WORKERS_TITLE_MARGIN, "[ WORKER TRAFFIC PROTOCOLS ]");
    attroff(COLOR_PAIR(TUI_COLOR_BORDERS) | A_BOLD);
    attron(A_UNDERLINE | A_BOLD);
    mvprintw(y++, TUI_COL_WORKERS_DATA_MARGIN,
             "ID   HTTP               HTTPS              DNS                "
             "TCP                UDP                OTHER");
    attroff(A_UNDERLINE | A_BOLD);

    for (uint16_t i = 0;
         i < telemetry->num_workers && y < max_y - TUI_ROW_BOTTOM_MARGIN; i++) {
      const worker_stats_t* w_stats = &telemetry->workers[i].stats;
      char h_buf[TUI_VAL_BUF_LEN];
      char hs_buf[TUI_VAL_BUF_LEN];
      char d_buf[TUI_VAL_BUF_LEN];
      char t_buf[TUI_VAL_BUF_LEN];
      char u_buf[TUI_VAL_BUF_LEN];
      char o_buf[TUI_VAL_BUF_LEN];
      mvprintw(y++, TUI_COL_WORKERS_DATA_MARGIN,
               "%-*d %-*s %-*s %-*s %-*s %-*s %-*s", TUI_WORKER_ID_WIDTH,
               telemetry->workers[i].worker_id, TUI_WORKER_COL_WIDTH,
               format_tui_value(h_buf, sizeof(h_buf),
                                w_stats->traffic[TRAFFIC_HTTP], hr),
               TUI_WORKER_COL_WIDTH,
               format_tui_value(hs_buf, sizeof(hs_buf),
                                w_stats->traffic[TRAFFIC_HTTPS], hr),
               TUI_WORKER_COL_WIDTH,
               format_tui_value(d_buf, sizeof(d_buf),
                                w_stats->traffic[TRAFFIC_DNS], hr),
               TUI_WORKER_COL_WIDTH,
               format_tui_value(t_buf, sizeof(t_buf),
                                w_stats->traffic[TRAFFIC_TCP], hr),
               TUI_WORKER_COL_WIDTH,
               format_tui_value(u_buf, sizeof(u_buf),
                                w_stats->traffic[TRAFFIC_UDP], hr),
               TUI_WORKER_COL_WIDTH,
               format_tui_value(o_buf, sizeof(o_buf),
                                w_stats->traffic[TRAFFIC_OTHER], hr));
    }
  }

  return y;
}

static void draw_spi_rules(int max_y, int max_x, int start_y,
                           const app_telemetry_t* telemetry, bool hr) {
  if (start_y < max_y - TUI_RULES_MIN_Y_PADDING) {
    mvhline(start_y, 1, ACS_HLINE, max_x - 2);
    attron(COLOR_PAIR(TUI_COLOR_BORDERS) | A_BOLD);
    mvprintw(start_y + 1, 4, "[ SPI FILTERING RULES ]");
    attroff(COLOR_PAIR(TUI_COLOR_BORDERS) | A_BOLD);

    spi_rule_engine_t* engine = telemetry->rule_engine;
    if (engine != NULL) {
      spi_ruleset_t* active =
          atomic_load_explicit(&engine->active_ruleset, memory_order_acquire);
      if (active != NULL && active->num_rules > 0) {
        int rule_cols = TUI_RULES_COLS;
        int rule_width = (max_x - TUI_RULES_MARGIN) / rule_cols;
        for (uint32_t i = 0; i < active->num_rules &&
                             (start_y + 2 + (int)(i / rule_cols)) < max_y - 2;
             i++) {
          spi_rule_t* r = &active->rules[i];
          uint64_t hits =
              atomic_load_explicit(&r->hit_count, memory_order_relaxed);
          int rx = TUI_RULES_X_OFFSET + ((int)(i % rule_cols) * rule_width);
          int ry = start_y + 2 + (int)(i / rule_cols);

          char name_buf[TUI_RULE_NAME_MAX_LEN + 1];
          if (strlen(r->name) > (size_t)TUI_RULE_NAME_MAX_LEN) {
            int visible_len = TUI_RULE_NAME_MAX_LEN - 3;
            (void)snprintf(name_buf, sizeof(name_buf), "%.*s...", visible_len,
                           r->name);
          } else {
            (void)snprintf(name_buf, sizeof(name_buf), "%-*s",
                           TUI_RULE_NAME_MAX_LEN, r->name);
          }

          char hits_buf[TUI_VAL_BUF_LEN];
          mvprintw(ry, rx, "%s: ", name_buf);
          attron(COLOR_PAIR(TUI_COLOR_HITS) | A_BOLD);
          printw("%-8s",
                 format_tui_value(hits_buf, sizeof(hits_buf), hits, hr));
          attroff(COLOR_PAIR(TUI_COLOR_HITS) | A_BOLD);
        }
      } else {
        mvprintw(start_y + 2, 4, "No active rules loaded.");
      }
    }
  }
}

static void draw_reload_notification(int max_y, int max_x, tui_t* tui) {
  if (tui->reload_notif.visible) {
    uint64_t now_tsc = rte_get_tsc_cycles();
    if (now_tsc - tui->reload_notif.shown_at_tsc >
        TUI_RELOAD_NOTIF_DURATION_SEC * rte_get_tsc_hz()) {
      tui->reload_notif.visible = false;
    } else {
      int msg_y = max_y - TUI_RELOAD_NOTIF_Y_OFFSET;
      mvhline(msg_y, 1, ' ', max_x - 2);
      attron(COLOR_PAIR(TUI_COLOR_ACTIVE) | A_BOLD);
      char msg_buf[TUI_MSG_BUF_LEN];
      const char* rules_path = app_get_rules_filepath(tui->app);
      (void)snprintf(msg_buf, sizeof(msg_buf),
                     ">>> SPI Rules Reloaded Successfully from %s <<<",
                     rules_path ? rules_path : "unknown");
      int msg_len = (int)strlen(msg_buf);
      mvprintw(msg_y, (max_x - msg_len) / 2, "%s", msg_buf);
      attroff(COLOR_PAIR(TUI_COLOR_ACTIVE) | A_BOLD);
    }
  }
}

static void draw_footer(int max_y, int max_x) {
  attron(COLOR_PAIR(TUI_COLOR_FOOTER) | A_BOLD);
  mvhline(max_y - TUI_FOOTER_Y_OFFSET, 0, ' ', max_x);
  mvprintw(
      max_y - TUI_FOOTER_Y_OFFSET, 2,
      "HOTKEYS:  [C] Clear Stats  |  [R] Reload Rules  |  [Q] Graceful Quit");
  attroff(COLOR_PAIR(TUI_COLOR_FOOTER) | A_BOLD);
}

static void draw_dashboard(tui_t* tui) {
  int max_y;
  int max_x;
  getmaxyx(stdscr, max_y, max_x);

  werase(stdscr);

  if (!check_terminal_size(max_y, max_x)) {
    return;
  }

  time_t now = time(NULL);
  long uptime = (long)(now - tui->start_time);

  // Retrieve core system metrics via telemetry snapshot
  app_telemetry_t telemetry;
  app_get_telemetry(tui->app, &telemetry);

  update_throughput(tui, &telemetry);

  // 1. Metrics Summary Box (Border)
  attron(COLOR_PAIR(TUI_COLOR_BORDERS));
  box(stdscr, 0, 0);
  attroff(COLOR_PAIR(TUI_COLOR_BORDERS));

  // 2. Header (Blue Bar)
  draw_header(max_x, uptime);

  const app_args_t* args = app_get_args(tui->app);
  bool hr = ((args != NULL) ? (int)args->human_readable : false) != 0;

  // Draw stats inside the box
  draw_system_stats(&tui->throughput, telemetry.total_bytes, hr);
  draw_dispatcher_stats(&telemetry, hr);
  draw_flow_table_stats(&telemetry, hr);

  // 3. Config Rows
  draw_config_section(max_x, tui->app);

  mvhline(TUI_ROW_CONFIG_HLINE2, 1, ACS_HLINE, max_x - 2);

  // 4. Workers Detail Table
  int next_y =
      draw_workers_table(max_y, &telemetry, tui->worker_throughput, hr);

  // 5. SPI Rule Hits Stats
  draw_spi_rules(max_y, max_x, next_y, &telemetry, hr);

  // Reload notification overlay
  draw_reload_notification(max_y, max_x, tui);

  // 6. Footer (Cyan Hotkeys Legend Bar)
  draw_footer(max_y, max_x);

  wrefresh(stdscr);
}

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
  init_pair(TUI_COLOR_FOOTER, COLOR_WHITE, COLOR_BLUE);   // Footer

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
      (void)fclose(tui->log_file);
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
    (void)fclose(tui->log_file);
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
