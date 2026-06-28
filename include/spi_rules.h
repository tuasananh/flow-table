/**
 * @file spi_rules.h
 * @brief Shallow Packet Inspection (SPI) Rule Engine for FlowTable.
 *
 * Implements rule parsing, packet classification against 5-tuple filtering rules,
 * thread-safe double-buffered configuration reload, and packet hit counting.
 */

#ifndef SPI_RULES_H
#define SPI_RULES_H

#include <rte_byteorder.h>
#include <rte_common.h>
#include <rte_spinlock.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "common.h"
#include "flow_table.h"  // For flow_key_t

/** Maximum number of rules supported in a ruleset */
#define MAX_RULES 256

/**
 * @brief Actions applied to packets matching an SPI rule.
 */
typedef enum {
  SPI_ACTION_FORWARD = 0, /**< Permit the packet and forward to worker destination */
  SPI_ACTION_DROP,        /**< Silently discard the packet */
  SPI_ACTION_LOG,         /**< Log the matching packet info and forward it */
  SPI_ACTION_COUNT        /**< Increment rule counters and forward the packet */
} spi_action_t;

/**
 * @brief Representation of an individual filtering rule.
 */
typedef struct {
  char name[MAX_RULE_NAME_LENGTH]; /**< Unique identifier name of the rule */
  uint8_t protocol;  /**< IP protocol (e.g. IPPROTO_TCP), or 0xFF (SPI_PROTO_ANY) for wildcard */
  rte_be32_t src_ip; /**< Source IPv4 address in Network Byte Order, or 0 for wildcard */
  rte_be32_t dst_ip; /**< Destination IPv4 address in Network Byte Order, or 0 for wildcard */
  rte_be16_t src_port; /**< Source TCP/UDP port in Network Byte Order, or 0 for wildcard */
  rte_be16_t dst_port; /**< Destination TCP/UDP port in Network Byte Order, or 0 for wildcard */
  spi_action_t action;  /**< Action to perform if packet matches this rule */
  _Atomic uint64_t hit_count; /**< Thread-safe atomic counter for matching packet hits */
  bool enabled; /**< Flag indicating whether the rule is currently active */
} spi_rule_t;

/**
 * @brief A container representing a complete set of active rules.
 */
typedef struct {
  spi_rule_t rules[MAX_RULES]; /**< Array of rules in priority order (first-match wins) */
  uint32_t num_rules;          /**< Number of parsed rules in the ruleset */
} spi_ruleset_t;

/**
 * @brief Rule Engine Context.
 *
 * Implements a double-buffered design (ruleset_A and ruleset_B) to allow
 * lock-free packet matching on worker cores concurrently with ruleset reloads.
 */
typedef struct {
  spi_ruleset_t ruleset_A; /**< Primary ruleset buffer */
  spi_ruleset_t ruleset_B; /**< Secondary ruleset buffer */
  _Atomic(spi_ruleset_t*) active_ruleset; /**< Atomic pointer to the currently active ruleset */
  rte_spinlock_t reload_lock;             /**< Spinlock serializing concurrent rule reload requests */
} spi_rule_engine_t;

/* API Functions */

/**
 * @brief Allocate and initialize a new SPI rule engine.
 *
 * Allocates the double-buffered rule engine on a cache-aligned boundary.
 *
 * @return Pointer to the allocated engine, or NULL on failure.
 */
spi_rule_engine_t* spi_rule_engine_new(void);

/**
 * @brief Free the SPI rule engine.
 *
 * Releases all allocated resources of the rule engine.
 *
 * @param engine Pointer to the rule engine to free.
 */
void spi_rule_engine_free(spi_rule_engine_t* engine);

/**
 * @brief Load initial rules into the engine from a configuration file.
 *
 * This function should only be called during application startup before worker threads
 * are launched. It loads rules into the primary ruleset buffer.
 *
 * @param engine Pointer to the rule engine.
 * @param filepath Path to the rule configuration file.
 * @return 0 on success, or negative error code on failure.
 */
int spi_rule_engine_load_rules(spi_rule_engine_t* engine, const char* filepath);

/**
 * @brief Reload rules from a configuration file at runtime.
 *
 * Parses the new rules into the inactive double buffer, then atomically updates
 * the active pointer to target the new ruleset. This call is thread-safe and non-blocking
 * for worker cores performing packet matches.
 *
 * @param engine Pointer to the rule engine.
 * @param filepath Path to the rule configuration file.
 * @return 0 on success, or negative error code on failure.
 */
int spi_rule_engine_reload(spi_rule_engine_t* engine, const char* filepath);

/**
 * @brief Perform Shallow Packet Inspection match on a packet flow key.
 *
 * Compares the packet's 5-tuple key against the active ruleset. The matching is
 * performed in priority order (first-match wins). If a match is found, the rule's
 * hit counter is atomically incremented.
 *
 * @param engine Pointer to the rule engine.
 * @param key Pointer to the packet's extracted 5-tuple flow key.
 * @param matched_rule_name Buffer to store the name of the matching rule (optional).
 * @param name_len Size of the matched_rule_name buffer.
 * @return The spi_action_t defined by the first matching rule, or SPI_ACTION_FORWARD.
 */
spi_action_t spi_rule_engine_match(spi_rule_engine_t* engine,
                                   const flow_key_t* key,
                                   char* matched_rule_name, size_t name_len);

#endif /* SPI_RULES_H */
