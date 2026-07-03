#ifndef AGING_H
#define AGING_H

#include <stdint.h>

#include "flow_table.h"

/**
 * @brief Spawn and start the background flow aging thread.
 *
 * Allocates and launches the POSIX thread executing the periodic flow aging
 * routine.
 *
 * @param table Reference to the shared flow table.
 * @param num_chunks Tuning scan chunks for aging.
 * @return 0 on success, negative error code on failure.
 */
int aging_thread_start(flow_table_t* table, uint32_t num_chunks);

/**
 * @brief Signal the aging thread to stop and wait for it to join.
 */
void aging_thread_stop(void);

#endif /* AGING_H */
