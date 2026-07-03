#include <arpa/inet.h>
#include <assert.h>
#include <netinet/in.h>
#include <rte_byteorder.h>
#include <rte_eal.h>
#include <rte_malloc.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>

#include "flow_table.h"
#include "spi_rules.h"

static void create_test_rules_file(const char* filepath) {
  FILE* f = fopen(filepath, "w");
  assert(f != NULL);
  // NOLINTBEGIN(cert-err33-c)
  fprintf(f, "# Mock rules for unit testing\n");
  fprintf(f, "HTTP_ALLOW,TCP,*,*,*,80,FORWARD\n");
  fprintf(f, "HTTPS_ALLOW,TCP,*,*,*,443,FORWARD\n");
  fprintf(f, "DNS_ALLOW,UDP,*,*,*,53,FORWARD\n");
  fprintf(f, "SSH_BLOCK,TCP,*,*,*,22,DROP\n");
  fprintf(f, "TEST_LOG,UDP,1.2.3.4,5.6.7.8,*,1000,LOG\n");
  fprintf(f, "TEST_COUNT,TCP,*,*,*,9000,COUNT\n");
  fprintf(f, "DEFAULT,*,*,*,*,*,FORWARD\n");
  fclose(f);
  // NOLINTEND(cert-err33-c)
}

static void create_reload_rules_file(const char* filepath) {
  FILE* f = fopen(filepath, "w");
  assert(f != NULL);
  // NOLINTBEGIN(cert-err33-c)
  fprintf(f, "# Mock rules for reloading test\n");
  fprintf(f, "SSH_ALLOW,TCP,*,*,*,22,FORWARD\n");
  fprintf(f, "DNS_BLOCK,UDP,*,*,*,53,DROP\n");
  fprintf(f, "DEFAULT,*,*,*,*,*,FORWARD\n");
  fclose(f);
  // NOLINTEND(cert-err33-c)
}

static void test_rules_lifecycle(void) {
  printf("test_rules_lifecycle: ");

  spi_rule_engine_t* engine = spi_rule_engine_new();
  assert(engine != NULL);

  const char* test_file = "test_rules_temp.cfg";
  create_test_rules_file(test_file);

  int ret = spi_rule_engine_load_rules(engine, test_file);
  assert(ret == 0);

  spi_ruleset_t* active =
      atomic_load_explicit(&engine->active_ruleset, memory_order_acquire);
  assert(active == &engine->ruleset_A);
  assert(active->num_rules == 7);

  // Validate rule 0: HTTP_ALLOW
  assert(strcmp(active->rules[0].name, "HTTP_ALLOW") == 0);
  assert(active->rules[0].protocol == IPPROTO_TCP);
  assert(active->rules[0].dst_port == rte_cpu_to_be_16(80));
  assert(active->rules[0].action == SPI_ACTION_FORWARD);

  // Validate rule 3: SSH_BLOCK
  assert(strcmp(active->rules[3].name, "SSH_BLOCK") == 0);
  assert(active->rules[3].protocol == IPPROTO_TCP);
  assert(active->rules[3].dst_port == rte_cpu_to_be_16(22));
  assert(active->rules[3].action == SPI_ACTION_DROP);

  // Validate rule 4: TEST_LOG (with IP checks)
  assert(strcmp(active->rules[4].name, "TEST_LOG") == 0);
  assert(active->rules[4].protocol == IPPROTO_UDP);
  struct in_addr src_addr;
  struct in_addr dst_addr;
  assert(inet_pton(AF_INET, "1.2.3.4", &src_addr) == 1);
  assert(inet_pton(AF_INET, "5.6.7.8", &dst_addr) == 1);
  assert(active->rules[4].src_ip == src_addr.s_addr);
  assert(active->rules[4].dst_ip == dst_addr.s_addr);
  assert(active->rules[4].dst_port == rte_cpu_to_be_16(1000));
  assert(active->rules[4].action == SPI_ACTION_LOG);

  spi_rule_engine_free(engine);
  (void)remove(test_file);
  printf("PASSED\n");
}

static void test_rules_matching(void) {
  printf("test_rules_matching: ");

  spi_rule_engine_t* engine = spi_rule_engine_new();
  assert(engine != NULL);

  const char* test_file = "test_rules_temp.cfg";
  create_test_rules_file(test_file);
  spi_rule_engine_load_rules(engine, test_file);

  // NOLINTNEXTLINE(readability-magic-numbers)
  char matched_name[64];

  // Test 1: Match HTTP
  flow_key_t key1 = {.protocol = IPPROTO_TCP,
                     .dst_port = rte_cpu_to_be_16(80),
                     .src_ip = 0,
                     .dst_ip = 0,
                     .src_port = rte_cpu_to_be_16(12345)};
  spi_action_t action1 =
      spi_rule_engine_match(engine, &key1, matched_name, sizeof(matched_name));
  assert(action1 == SPI_ACTION_FORWARD);
  assert(strcmp(matched_name, "HTTP_ALLOW") == 0);

  // Test 2: Match SSH Drop
  flow_key_t key2 = {.protocol = IPPROTO_TCP,
                     .dst_port = rte_cpu_to_be_16(22),
                     .src_ip = 0,
                     .dst_ip = 0,
                     .src_port = rte_cpu_to_be_16(54321)};
  spi_action_t action2 =
      spi_rule_engine_match(engine, &key2, matched_name, sizeof(matched_name));
  assert(action2 == SPI_ACTION_DROP);
  assert(strcmp(matched_name, "SSH_BLOCK") == 0);

  // Test 3: Match LOG (IP checks)
  struct in_addr src_addr;
  struct in_addr dst_addr;
  assert(inet_pton(AF_INET, "1.2.3.4", &src_addr) == 1);
  assert(inet_pton(AF_INET, "5.6.7.8", &dst_addr) == 1);
  flow_key_t key3 = {.protocol = IPPROTO_UDP,
                     .src_ip = src_addr.s_addr,
                     .dst_ip = dst_addr.s_addr,
                     .src_port = rte_cpu_to_be_16(500),
                     .dst_port = rte_cpu_to_be_16(1000)};
  spi_action_t action3 =
      spi_rule_engine_match(engine, &key3, matched_name, sizeof(matched_name));
  assert(action3 == SPI_ACTION_LOG);
  assert(strcmp(matched_name, "TEST_LOG") == 0);

  // Test 4: Default Fallback (DNS over TCP should fall back to DEFAULT rule)
  flow_key_t key4 = {.protocol = IPPROTO_TCP,
                     .dst_port = rte_cpu_to_be_16(53),
                     .src_ip = 0,
                     .dst_ip = 0,
                     .src_port = rte_cpu_to_be_16(8080)};
  spi_action_t action4 =
      spi_rule_engine_match(engine, &key4, matched_name, sizeof(matched_name));
  assert(action4 == SPI_ACTION_FORWARD);
  assert(strcmp(matched_name, "DEFAULT") == 0);

  // Test 5: Verify Atomic Hit Counter
  spi_ruleset_t* active =
      atomic_load_explicit(&engine->active_ruleset, memory_order_acquire);
  uint64_t http_hits =
      atomic_load_explicit(&active->rules[0].hit_count, memory_order_relaxed);
  assert(http_hits == 1);
  uint64_t ssh_hits =
      atomic_load_explicit(&active->rules[3].hit_count, memory_order_relaxed);
  assert(ssh_hits == 1);
  uint64_t default_hits =
      // NOLINTNEXTLINE(readability-magic-numbers)
      atomic_load_explicit(&active->rules[6].hit_count, memory_order_relaxed);
  assert(default_hits == 1);

  spi_rule_engine_free(engine);
  (void)remove(test_file);
  printf("PASSED\n");
}

static void test_rules_reload(void) {
  printf("test_rules_reload: ");

  spi_rule_engine_t* engine = spi_rule_engine_new();
  assert(engine != NULL);

  const char* test_file = "test_rules_temp.cfg";
  const char* reload_file = "test_rules_reload_temp.cfg";
  create_test_rules_file(test_file);
  create_reload_rules_file(reload_file);

  spi_rule_engine_load_rules(engine, test_file);

  // NOLINTNEXTLINE(readability-magic-numbers)
  char matched_name[64];

  // SSH should be blocked in old rules
  flow_key_t ssh_key = {
      .protocol = IPPROTO_TCP,
      .dst_port = rte_cpu_to_be_16(22),
  };
  assert(spi_rule_engine_match(engine, &ssh_key, matched_name,
                               sizeof(matched_name)) == SPI_ACTION_DROP);

  // Reload rules
  int ret = spi_rule_engine_reload(engine, reload_file);
  assert(ret == 0);

  // Now SSH should be allowed in the new active ruleset!
  assert(spi_rule_engine_match(engine, &ssh_key, matched_name,
                               sizeof(matched_name)) == SPI_ACTION_FORWARD);
  assert(strcmp(matched_name, "SSH_ALLOW") == 0);

  // DNS (UDP port 53) should now be blocked
  flow_key_t dns_key = {
      .protocol = IPPROTO_UDP,
      .dst_port = rte_cpu_to_be_16(53),
  };
  assert(spi_rule_engine_match(engine, &dns_key, matched_name,
                               sizeof(matched_name)) == SPI_ACTION_DROP);
  assert(strcmp(matched_name, "DNS_BLOCK") == 0);

  spi_rule_engine_free(engine);
  (void)remove(test_file);
  (void)remove(reload_file);
  printf("PASSED\n");
}

int main(void) {
  char* eal_args[] = {"test_spi_rules", "-l", "0", "--no-huge", "-m",
                      "1024",           NULL};
  const int argc = 6;
  int ret = rte_eal_init(argc, eal_args);
  assert(ret >= 0);

  printf("Running spi_rules tests...\n\n");
  test_rules_lifecycle();
  test_rules_matching();
  test_rules_reload();

  printf("\nAll spi_rules tests PASSED!\n");
  rte_eal_cleanup();
  return 0;
}
