#include "spi_rules.h"

#include <arpa/inet.h>
#include <float.h>
#include <netinet/in.h>
#include <rte_branch_prediction.h>
#include <rte_build_config.h>
#include <rte_byteorder.h>
#include <rte_common.h>
#include <rte_cycles.h>
#include <rte_ip.h>
#include <rte_log.h>
#include <rte_malloc.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>

#include "flow_table.h"

#define RTE_LOGTYPE_SPI RTE_LOGTYPE_USER1
#define SPI_PROTO_ANY 0xFF
#define MAX_LINE_LEN 256

static char* get_token(char* line, char** saveptr) {
  char* token = strtok_r(line, ",", saveptr);
  if (token == NULL) {
    return NULL;
  }
  while (*token == ' ') {
    token++;
  }
  return token;
}

static int parse_ip(const char* token, rte_be32_t* ip_out) {
  if (strcmp(token, "*") == 0) {
    *ip_out = 0;
    return 0;
  }
  struct in_addr addr;
  if (inet_pton(AF_INET, token, &addr) != 1) {
    return -1;
  }
  *ip_out = addr.s_addr;
  return 0;
}

enum { DECIMAL_BASE = 10, MAX_PORT = 65535, MAX_PROTOCOL = 255 };

static int parse_port(const char* token, rte_be16_t* port_out) {
  if (strcmp(token, "*") == 0) {
    *port_out = 0;
    return 0;
  }
  char* endptr = NULL;
  long val = strtol(token, &endptr, DECIMAL_BASE);
  if (endptr == token || val < 0 || val > MAX_PORT) {
    return -1;
  }
  *port_out = rte_cpu_to_be_16((uint16_t)val);
  return 0;
}

static int parse_rule_line(char* line, spi_rule_t* r) {
  // Line format: Rule_Name,Protocol,Src_IP,Dst_IP,Src_Port,Dst_Port,Action
  char* saveptr = NULL;

  // Rule Name
  char* token = get_token(line, &saveptr);
  if (token == NULL) {
    return -1;
  }
  (void)snprintf(r->name, sizeof(r->name), "%s", token);

  // Protocol
  token = get_token(NULL, &saveptr);
  if (token == NULL) {
    return -1;
  }
  if (strcmp(token, "*") == 0) {
    r->protocol = SPI_PROTO_ANY;
  } else if (strcasecmp(token, "TCP") == 0) {
    r->protocol = IPPROTO_TCP;
  } else if (strcasecmp(token, "UDP") == 0) {
    r->protocol = IPPROTO_UDP;
  } else {
    char* endptr = NULL;
    long val = strtol(token, &endptr, DECIMAL_BASE);
    if (endptr == token || val < 0 || val > MAX_PROTOCOL) {
      return -1;
    }
    r->protocol = (uint8_t)val;
  }

  // Src IP
  token = get_token(NULL, &saveptr);
  if (token == NULL || parse_ip(token, &r->src_ip) < 0) {
    return -1;
  }

  // Dst IP
  token = get_token(NULL, &saveptr);
  if (token == NULL || parse_ip(token, &r->dst_ip) < 0) {
    return -1;
  }

  // Src Port
  token = get_token(NULL, &saveptr);
  if (token == NULL || parse_port(token, &r->src_port) < 0) {
    return -1;
  }

  // Dst Port
  token = get_token(NULL, &saveptr);
  if (token == NULL || parse_port(token, &r->dst_port) < 0) {
    return -1;
  }

  // Action
  token = get_token(NULL, &saveptr);
  if (token == NULL) {
    return -1;
  }
  // Trim trailing newline or spaces if present
  size_t len = strlen(token);
  while (len > 0 && (token[len - 1] == '\n' || token[len - 1] == '\r' ||
                     token[len - 1] == ' ')) {
    token[len - 1] = '\0';
    len--;
  }

  if (strcasecmp(token, "FORWARD") == 0) {
    r->action = SPI_ACTION_FORWARD;
  } else if (strcasecmp(token, "DROP") == 0) {
    r->action = SPI_ACTION_DROP;
  } else if (strcasecmp(token, "LOG") == 0) {
    r->action = SPI_ACTION_LOG;
  } else if (strcasecmp(token, "COUNT") == 0) {
    r->action = SPI_ACTION_COUNT;
  } else {
    return -1;  // Invalid Action
  }

  atomic_init(&r->hit_count, 0);
  r->enabled = true;
  return 0;
}

static int load_rules_from_file(spi_ruleset_t* ruleset, const char* filepath) {
  FILE* f = fopen(filepath, "r");
  if (f == NULL) {
    return -1;
  }

  char line[MAX_LINE_LEN];
  ruleset->num_rules = 0;

  while (fgets(line, sizeof(line), f) != NULL) {
    // Trim leading whitespace
    char* ptr = line;
    while (*ptr == ' ' || *ptr == '\t') {
      ptr++;
    }

    // Ignore comments and empty lines
    if (*ptr == '#' || *ptr == '\n' || *ptr == '\r' || *ptr == '\0') {
      continue;
    }

    if (ruleset->num_rules >= MAX_RULES) {
      RTE_LOG(
          WARNING, USER1,
          "Maximum rule limit (%d) reached, ignoring remainder of rule file\n",
          MAX_RULES);
      break;
    }

    spi_rule_t* r = &ruleset->rules[ruleset->num_rules];
    if (parse_rule_line(ptr, r) == 0) {
      ruleset->num_rules++;
    } else {
      RTE_LOG(ERR, USER1, "Failed to parse rule line: %s\n", line);
    }
  }

  (void)fclose(f);
  return 0;
}

spi_rule_engine_t* spi_rule_engine_new(void) {
  spi_rule_engine_t* engine = rte_zmalloc(
      "spi_rule_engine", sizeof(spi_rule_engine_t), RTE_CACHE_LINE_SIZE);
  if (engine == NULL) {
    return NULL;
  }

  rte_spinlock_init(&engine->reload_lock);
  atomic_init(&engine->active_ruleset, &engine->ruleset_A);
  return engine;
}

void spi_rule_engine_free(spi_rule_engine_t* engine) {
  if (engine != NULL) {
    rte_free(engine);
  }
}

int spi_rule_engine_load_rules(spi_rule_engine_t* engine,
                               const char* filepath) {
  if (unlikely(engine == NULL || filepath == NULL)) {
    return -EINVAL;
  }
  return load_rules_from_file(&engine->ruleset_A, filepath);
}

int spi_rule_engine_reload(spi_rule_engine_t* engine, const char* filepath) {
  if (unlikely(engine == NULL || filepath == NULL)) {
    return -EINVAL;
  }

  rte_spinlock_lock(&engine->reload_lock);

  // Identify inactive ruleset
  spi_ruleset_t* active =
      atomic_load_explicit(&engine->active_ruleset, memory_order_acquire);
  spi_ruleset_t* inactive =
      (active == &engine->ruleset_A) ? &engine->ruleset_B : &engine->ruleset_A;

  // Load new rules into inactive ruleset
  int ret = load_rules_from_file(inactive, filepath);
  if (ret < 0) {
    rte_spinlock_unlock(&engine->reload_lock);
    return ret;
  }

  // Atomically swap pointer
  atomic_store_explicit(&engine->active_ruleset, inactive,
                        memory_order_release);

  rte_spinlock_unlock(&engine->reload_lock);
  return 0;
}

spi_action_t spi_rule_engine_match(spi_rule_engine_t* engine,
                                   const flow_key_t* key,
                                   char* matched_rule_name, size_t name_len) {
  if (unlikely(engine == NULL || key == NULL)) {
    return SPI_ACTION_FORWARD;
  }

  spi_ruleset_t* active =
      atomic_load_explicit(&engine->active_ruleset, memory_order_acquire);
  if (unlikely(active == NULL || active->num_rules == 0)) {
    return SPI_ACTION_FORWARD;
  }

  for (uint32_t i = 0; i < active->num_rules; i++) {
    spi_rule_t* r = &active->rules[i];
    if (!r->enabled) {
      continue;
    }

    // Match Protocol
    if (r->protocol != SPI_PROTO_ANY && r->protocol != key->protocol) {
      continue;
    }

    // Match IPs
    if (r->src_ip != 0 && r->src_ip != key->src_ip) {
      continue;
    }
    if (r->dst_ip != 0 && r->dst_ip != key->dst_ip) {
      continue;
    }

    // Match Ports
    if (r->src_port != 0 && r->src_port != key->src_port) {
      continue;
    }
    if (r->dst_port != 0 && r->dst_port != key->dst_port) {
      continue;
    }

    // Match found!
    atomic_fetch_add_explicit(&r->hit_count, 1, memory_order_relaxed);
    if (matched_rule_name != NULL) {
      (void)snprintf(matched_rule_name, name_len, "%s", r->name);
    }
    return r->action;
  }

  return SPI_ACTION_FORWARD;
}
