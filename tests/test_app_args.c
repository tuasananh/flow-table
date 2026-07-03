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
  assert(args.port_id == 0);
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
                  NULL};
  // NOLINTNEXTLINE(readability-magic-numbers)
  int ret = app_parse_args(12, argv, &args);
  assert(ret == 0);
  assert(args.num_workers == 8);
  assert(args.flow_timeout_seconds == 10);
  assert(strcmp(args.rules_filepath, "custom_rules.cfg") == 0);
  assert(strcmp(args.log_filepath, "custom_log.log") == 0);
  assert(args.log_to_file == true);
  assert(args.headless == true);
  assert(args.port_id == 2);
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

int main(void) {
  printf("Running app_args tests...\n\n");
  test_parse_defaults();
  test_parse_valid();
  test_parse_invalid_worker();
  test_parse_unexpected_positional();
  test_parse_filename_too_long();
  test_parse_invalid_port();
  printf("\nAll app_args tests PASSED!\n");
  return 0;
}
