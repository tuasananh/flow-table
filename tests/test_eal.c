#include <assert.h>
#include <rte_eal.h>

#include "test_common.h"

static void test_rte_eal_init_failed_when_invalid_args(void) {
  char* args[] = {"flow-table", "-l", "9999", NULL};
  int ret = rte_eal_init(3, args);
  // 9999 lcore is non existent
  assert(ret < 0);
  PASS();
}

static void test_rte_eal_init_succeeded_when_valid_args(void) {
  // Core 0 and no Hugepage
  char* args[] = {"flow-table", "-l", "0", "--no-huge", NULL};
  int ret = rte_eal_init(4, args);
  assert(ret >= 0);
  PASS();
}

int main(void) {
  test_rte_eal_init_failed_when_invalid_args();
  test_rte_eal_init_succeeded_when_valid_args();
}
