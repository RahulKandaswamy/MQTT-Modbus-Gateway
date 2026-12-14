// Host-side unit tests for the defaults-boot getter (system_health_mode,
// ISS-042, ADR 0022).
// Run with:  pio test -e native -f test_system_health_mode
//
// The flag is process state published once per boot, so the tests run in a
// fixed order: before the "health record" step, then after it.

#include <unity.h>

#include "system_health.h"

void setUp(void) {}
void tearDown(void) {}

void test_getter_false_before_health_record_step(void) {
  TEST_ASSERT_FALSE(system_health_defaults_boot());
  TEST_ASSERT_FALSE(system_health_defaults_boot());  // reading changes nothing
}

void test_getter_true_after_step_published_defaults(void) {
  system_health_mode_publish(true);  // what system_health_boot() does at streak >= 5
  TEST_ASSERT_TRUE(system_health_defaults_boot());
}

void test_second_publish_ignored_mode_fixed_for_the_boot(void) {
  system_health_mode_publish(false);
  TEST_ASSERT_TRUE(system_health_defaults_boot());
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_getter_false_before_health_record_step);
  RUN_TEST(test_getter_true_after_step_published_defaults);
  RUN_TEST(test_second_publish_ignored_mode_fixed_for_the_boot);
  return UNITY_END();
}
