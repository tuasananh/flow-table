#ifndef APP_ARGS_H
#define APP_ARGS_H

#include <stdint.h>

typedef struct app_args {
  uint16_t num_workers;
  uint64_t flow_timeout_seconds;
} app_args_t;

int parse_app_args(int argc, char** argv, app_args_t* out_args);

#endif /* APP_ARGS_H */
