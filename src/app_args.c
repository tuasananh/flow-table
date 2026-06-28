#include "app_args.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common.h"

static void print_usage(const char* prgname) {
  printf(
      "%s [EAL options] -- [-w <num>] [-t <sec>]\n"
      "  -w <num>: Number of worker threads to spawn (default 4)\n"
      "  -t <sec>: Flow inactivity timeout in seconds (default 5)\n",
      prgname);
}

int parse_app_args(int argc, char** argv, app_args_t* out_args) {
  const int decimal_base = 10;
  out_args->num_workers = DEFAULT_WORKERS;
  out_args->flow_timeout_seconds = DEFAULT_TIMEOUT_SEC;
  for (int i = 1; i < argc; i++) {
    if (strcmp(argv[i], "-w") == 0) {
      if (i + 1 >= argc) {
        (void)fprintf(stderr, "Error: -w option requires an argument\n");
        return -1;
      }
      char* endptr;
      long val = strtol(argv[++i], &endptr, decimal_base);
      if (*endptr != '\0' || val < 1 || val > MAX_WORKERS) {
        (void)fprintf(stderr, "Error: workers must be between 1 and %d\n",
                      MAX_WORKERS);
        return -1;
      }
      out_args->num_workers = val;
    } else if (strcmp(argv[i], "-t") == 0) {
      if (i + 1 >= argc) {
        (void)fprintf(stderr, "Error: -t option requires an argument\n");
        return -1;
      }
      char* endptr;
      long val = strtol(argv[++i], &endptr, decimal_base);
      if (*endptr != '\0' || val < 1 || val > MAX_TIMEOUT_SEC) {
        (void)fprintf(stderr,
                      "Error: timeout must be between 1 and %d seconds\n",
                      MAX_TIMEOUT_SEC);
        return -1;
      }
      out_args->flow_timeout_seconds = val;
    } else {
      print_usage(argv[0]);
      return -1;
    }
  }
  return 0;
}
