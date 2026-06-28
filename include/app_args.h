#ifndef APP_ARGS_H
#define APP_ARGS_H

#include <stdint.h>

/**
 * @struct app_args
 * @brief Structure containing parsed command-line arguments for the
 * application.
 */
typedef struct app_args {
  /** Number of worker threads to spawn */
  uint16_t num_workers;
  /** Inactivity timeout in seconds for aged flow deletion */
  uint64_t flow_timeout_seconds;
} app_args_t;

/**
 * @brief Parse the custom command-line arguments of the application.
 *
 * Extracts and validates worker thread count and flow timeout options from
 * argv.
 *
 * @param argc Number of command-line arguments.
 * @param argv Array of command-line argument strings.
 * @param out_args Pointer to app_args_t where parsed options will be stored.
 * @return 0 on success.
 * @return -1 if invalid or unknown arguments are encountered.
 */
int parse_app_args(int argc, char** argv, app_args_t* out_args);

#endif /* APP_ARGS_H */
