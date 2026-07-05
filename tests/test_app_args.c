#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "app_args.h"
#include "common.h"
#include "test_common.h"

static void test_parse_defaults(void) {
  app_args_t args;
  char* argv[] = {"flowtable", NULL};
  int ret = app_parse_args(1, argv, &args);
  assert(ret == 0);
  assert(args.num_workers == DEFAULT_WORKERS);
  assert(args.flow_timeout_seconds == DEFAULT_TIMEOUT_SEC);
  assert(strcmp(args.rules_filepath, DEFAULT_RULES_FILE) == 0);
  assert(strcmp(args.log_filepath, DEFAULT_LOG_FILE) == 0);
  assert(args.log_to_file == false);
  assert(args.headless == false);
  assert(args.human_readable == false);
  assert(args.port_id == 0);
  assert(args.ring_size == DEFAULT_RING_SIZE);
  assert(args.flow_capacity == DEFAULT_FLOW_CAPACITY);
  assert(args.pool_size == DEFAULT_POOL_SIZE);
  assert(args.cache_size == DEFAULT_CACHE_SIZE);
  assert(args.aging_chunks == DEFAULT_AGING_CHUNKS);
  PASS();
}

static void test_parse_valid(void) {
  app_args_t args;
  char* argv[] = {"flowtable",
                  "-w",
                  "8",
                  "-t",
                  "10",
                  "-r",
                  "custom_rules.cfg",
                  "-g",
                  "custom_log.log",
                  "--headless",
                  "-p",
                  "2",
                  "--ring-size",
                  "8192",
                  "-c",
                  "262144",
                  "--pool-size",
                  "500000",
                  "--cache-size",
                  "256",
                  "--aging-chunks",
                  "128",
                  NULL};
  // NOLINTNEXTLINE(readability-magic-numbers)
  int ret = app_parse_args(22, argv, &args);
  assert(ret == 0);
  assert(args.num_workers == 8);
  assert(args.flow_timeout_seconds == 10);
  assert(strcmp(args.rules_filepath, "custom_rules.cfg") == 0);
  assert(strcmp(args.log_filepath, "custom_log.log") == 0);
  assert(args.log_to_file == true);
  assert(args.headless == true);
  assert(args.port_id == 2);
  assert(args.ring_size == 8192);
  assert(args.flow_capacity == 262144);
  assert(args.pool_size == 500000);
  assert(args.cache_size == 256);
  assert(args.aging_chunks == 128);
  PASS();
}

static void test_parse_invalid_worker(void) {
  app_args_t args;
  char* argv[] = {"flowtable", "-w", "999", NULL};
  int ret = app_parse_args(3, argv, &args);
  assert(ret < 0);
  PASS();
}

static void test_parse_unexpected_positional(void) {
  app_args_t args;
  char* argv[] = {"flowtable", "unexpected_arg", NULL};
  int ret = app_parse_args(2, argv, &args);
  assert(ret < 0);
  PASS();
}

static void test_parse_filename_too_long(void) {
  app_args_t args;
  // NOLINTNEXTLINE(readability-magic-numbers)
  char too_long[300];
  memset(too_long, 'a', sizeof(too_long) - 1);
  too_long[sizeof(too_long) - 1] = '\0';

  char* argv[] = {"flowtable", "-r", too_long, NULL};
  int ret = app_parse_args(3, argv, &args);
  assert(ret < 0);
  PASS();
}

static void test_parse_invalid_port(void) {
  app_args_t args;
  // RTE_MAX_ETHPORTS is usually 32 or 64. 9999 is definitely out of bounds.
  char* argv[] = {"flowtable", "-p", "9999", NULL};
  int ret = app_parse_args(3, argv, &args);
  assert(ret < 0);
  PASS();
}

static void test_parse_invalid_ring_size(void) {
  app_args_t args;
  // Not a power of 2
  char* argv1[] = {"flowtable", "--ring-size", "5000", NULL};
  int ret = app_parse_args(3, argv1, &args);
  assert(ret < 0);

  // Too small
  char* argv2[] = {"flowtable", "--ring-size", "512", NULL};
  ret = app_parse_args(3, argv2, &args);
  assert(ret < 0);

  // Too large
  char* argv3[] = {"flowtable", "--ring-size", "2000000", NULL};
  ret = app_parse_args(3, argv3, &args);
  assert(ret < 0);
  PASS();
}

static void test_parse_invalid_capacity(void) {
  app_args_t args;
  // Not a power of 2
  char* argv1[] = {"flowtable", "-c", "5000", NULL};
  int ret = app_parse_args(3, argv1, &args);
  assert(ret < 0);

  // Too small
  char* argv2[] = {"flowtable", "-c", "512", NULL};
  ret = app_parse_args(3, argv2, &args);
  assert(ret < 0);

  // Too large
  char* argv3[] = {"flowtable", "-c", "33554432", NULL};
  ret = app_parse_args(3, argv3, &args);
  assert(ret < 0);
  PASS();
}

static void test_parse_invalid_pool_cache(void) {
  app_args_t args;
  // Pool size too small
  char* argv1[] = {"flowtable", "--pool-size", "500", NULL};
  int ret = app_parse_args(3, argv1, &args);
  assert(ret < 0);

  // Pool size too large
  char* argv2[] = {"flowtable", "--pool-size", "33554432", NULL};
  ret = app_parse_args(3, argv2, &args);
  assert(ret < 0);

  // Cache size too large
  char* argv3[] = {"flowtable", "--cache-size", "999", NULL};
  ret = app_parse_args(3, argv3, &args);
  assert(ret < 0);
  PASS();
}

static void test_parse_invalid_aging_chunks(void) {
  app_args_t args;
  // Too small
  char* argv1[] = {"flowtable", "--aging-chunks", "0", NULL};
  int ret = app_parse_args(3, argv1, &args);
  assert(ret < 0);

  // Too large
  char* argv2[] = {"flowtable", "--aging-chunks", "9999", NULL};
  ret = app_parse_args(3, argv2, &args);
  assert(ret < 0);
  PASS();
}

static void test_parse_human_readable(void) {
  app_args_t args;
  char* argv1[] = {"flowtable", "-h", NULL};
  int ret = app_parse_args(2, argv1, &args);
  assert(ret == 0);
  assert(args.human_readable == true);

  char* argv2[] = {"flowtable", "--human-readable", NULL};
  ret = app_parse_args(2, argv2, &args);
  assert(ret == 0);
  assert(args.human_readable == true);
  PASS();
}

int main(void) {
  printf("Running app_args tests...\n\n");
  test_parse_defaults();
  test_parse_valid();
  test_parse_human_readable();
  test_parse_invalid_worker();
  test_parse_unexpected_positional();
  test_parse_filename_too_long();
  test_parse_invalid_port();
  test_parse_invalid_ring_size();
  test_parse_invalid_capacity();
  test_parse_invalid_pool_cache();
  test_parse_invalid_aging_chunks();
  printf("\nAll app_args tests PASSED!\n");
  return 0;
}
