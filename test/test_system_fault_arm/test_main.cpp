// Host-side unit tests for the crash-surviving fault switch behind
// `fault crash-config on|off` (system_fault_arm, ISS-042 hardware test).
// Run with:  pio test -e native -f test_system_fault_arm

#include <string.h>
#include <unity.h>

#include "system_fault_arm.h"

void setUp(void) {}
void tearDown(void) {}

void test_arm_then_read_after_crash_reset(void) {
  system_fault_arm_word_t w;
  system_fault_arm_set(&w, true);
  TEST_ASSERT_TRUE(system_fault_arm_is_set(&w, false));  // panic / watchdog / planned: kept
  TEST_ASSERT_TRUE(system_fault_arm_is_set(&w, false));  // reading does not consume it
}

void test_off_disarms(void) {
  system_fault_arm_word_t w;
  system_fault_arm_set(&w, true);
  system_fault_arm_set(&w, false);
  TEST_ASSERT_FALSE(system_fault_arm_is_set(&w, false));
  TEST_ASSERT_EQUAL_HEX32(0u, w.magic);
  TEST_ASSERT_EQUAL_HEX32(0u, w.inverse);
}

void test_power_reset_reads_off_even_if_pattern_survived(void) {
  system_fault_arm_word_t w;
  system_fault_arm_set(&w, true);
  TEST_ASSERT_FALSE(system_fault_arm_is_set(&w, true));
}

void test_garbage_reads_off(void) {
  system_fault_arm_word_t w;
  static const uint8_t kPatterns[] = {0x00, 0xFF, 0xA5, 0x5A};
  for (size_t i = 0; i < sizeof(kPatterns); i++) {
    memset(&w, kPatterns[i], sizeof(w));
    TEST_ASSERT_FALSE(system_fault_arm_is_set(&w, false));
  }
  // magic alone (inverse wrong) is not armed
  w.magic = SYSTEM_FAULT_ARM_MAGIC;
  w.inverse = SYSTEM_FAULT_ARM_MAGIC;
  TEST_ASSERT_FALSE(system_fault_arm_is_set(&w, false));
  w.inverse = ~SYSTEM_FAULT_ARM_MAGIC ^ 1u;
  TEST_ASSERT_FALSE(system_fault_arm_is_set(&w, false));
}

void test_null_is_safe(void) {
  system_fault_arm_set(NULL, true);
  TEST_ASSERT_FALSE(system_fault_arm_is_set(NULL, false));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_arm_then_read_after_crash_reset);
  RUN_TEST(test_off_disarms);
  RUN_TEST(test_power_reset_reads_off_even_if_pattern_survived);
  RUN_TEST(test_garbage_reads_off);
  RUN_TEST(test_null_is_safe);
  return UNITY_END();
}
