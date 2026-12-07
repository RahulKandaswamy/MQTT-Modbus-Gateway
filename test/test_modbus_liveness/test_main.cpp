// Host-side unit tests for the "eModbus worker hung" rule (ISS-043).
// Run with:  pio test -e native -f test_modbus_liveness

#include <stdint.h>
#include <unity.h>

#include "modbus_liveness.h"

void setUp(void) {}
void tearDown(void) {}

// Callback + idle stamp terms of the limit (1800 + 3000).
static const uint32_t CI = MODBUS_LIVENESS_CALLBACK_MS + MODBUS_LIVENESS_IDLE_STAMP_MAX_AGE_MS;

/* ------------------------------------------------------------ constants */

void test_callback_and_idle_terms(void) {
  TEST_ASSERT_EQUAL_UINT32(1800u, MODBUS_LIVENESS_CALLBACK_MS);
  TEST_ASSERT_EQUAL_UINT32(4800u, CI);
}

/* ------------------------------------------------------------ frame time */

void test_frame_ms_common_baud_rates(void) {
  // 1032 chars x 11 bits x 1000 = 11352000 bit-ms, rounded up per baud rate.
  TEST_ASSERT_EQUAL_UINT32(1183u, modbus_liveness_frame_ms(9600));    // 1182.5
  TEST_ASSERT_EQUAL_UINT32(592u, modbus_liveness_frame_ms(19200));    // 591.25
  TEST_ASSERT_EQUAL_UINT32(99u, modbus_liveness_frame_ms(115200));    // 98.5
  TEST_ASSERT_EQUAL_UINT32(9460u, modbus_liveness_frame_ms(1200));    // exact
  TEST_ASSERT_EQUAL_UINT32(37840u, modbus_liveness_frame_ms(300));    // exact
}

void test_frame_ms_extreme_baud_rates(void) {
  TEST_ASSERT_EQUAL_UINT32(11352000u, modbus_liveness_frame_ms(1));   // no overflow
  TEST_ASSERT_EQUAL_UINT32(1u, modbus_liveness_frame_ms(UINT32_MAX)); // rounded up, never 0
}

void test_frame_ms_zero_baud_uses_slowest_sane_rate(void) {
  TEST_ASSERT_EQUAL_UINT32(modbus_liveness_frame_ms(MODBUS_LIVENESS_DEFAULT_SLOW_BAUD),
                           modbus_liveness_frame_ms(0));
  TEST_ASSERT_EQUAL_UINT32(37840u, modbus_liveness_frame_ms(0));
}

/* ------------------------------------------------------------ limit */

void test_limit_default_config_near_floor(void) {
  // 9600 baud, timeout 2000: 6000 + 1183 + 1800 + 3000
  TEST_ASSERT_EQUAL_UINT32(11983u, modbus_liveness_limit_ms(2000, 9600));
}

void test_limit_floor_for_short_timeouts(void) {
  TEST_ASSERT_EQUAL_UINT32(10000u, modbus_liveness_limit_ms(0, 115200));
  TEST_ASSERT_EQUAL_UINT32(10000u, modbus_liveness_limit_ms(1, 9600));
  TEST_ASSERT_EQUAL_UINT32(10000u, modbus_liveness_limit_ms(1000, 9600));  // 8983 < floor
  TEST_ASSERT_EQUAL_UINT32(10000u, modbus_liveness_limit_ms(1339, 9600));  // exactly 10000
  TEST_ASSERT_EQUAL_UINT32(10003u, modbus_liveness_limit_ms(1340, 9600));
}

void test_limit_grows_with_timeout_and_slow_baud(void) {
  TEST_ASSERT_EQUAL_UINT32(3u * 3400u + 9460u + CI, modbus_liveness_limit_ms(3400, 1200));  // 24460
  TEST_ASSERT_EQUAL_UINT32(196605u + 1183u + CI, modbus_liveness_limit_ms(65535, 9600));    // config max timeout
  TEST_ASSERT_EQUAL_UINT32(6000u + 37840u + CI, modbus_liveness_limit_ms(2000, 300));
  TEST_ASSERT_EQUAL_UINT32(6000u + 1u + CI, modbus_liveness_limit_ms(2000, UINT32_MAX));
}

void test_limit_zero_baud_as_slowest_sane_rate(void) {
  TEST_ASSERT_EQUAL_UINT32(modbus_liveness_limit_ms(2000, MODBUS_LIVENESS_DEFAULT_SLOW_BAUD),
                           modbus_liveness_limit_ms(2000, 0));
  TEST_ASSERT_EQUAL_UINT32(48640u, modbus_liveness_limit_ms(2000, 0));
}

void test_limit_one_baud_without_overflow(void) {
  // Config extremes (timeout 65535, 1 baud): exact, about 3.2 h, below the cap.
  TEST_ASSERT_EQUAL_UINT32(196605u + 11352000u + CI, modbus_liveness_limit_ms(65535, 1));
  // Out of config range: saturates at the cap instead of wrapping.
  TEST_ASSERT_EQUAL_UINT32(MODBUS_LIVENESS_LIMIT_MAX_MS, modbus_liveness_limit_ms(UINT32_MAX, 1));
  TEST_ASSERT_EQUAL_UINT32(MODBUS_LIVENESS_LIMIT_MAX_MS, modbus_liveness_limit_ms(UINT32_MAX, 9600));
  TEST_ASSERT_EQUAL_UINT32(MODBUS_LIVENESS_LIMIT_MAX_MS, modbus_liveness_limit_ms(0x40000000u, 1));
}

/* ------------------------------------------------------------ idle bus */

void test_idle_bus_never_stuck(void) {
  TEST_ASSERT_FALSE(modbus_liveness_stuck(1000000u, 0u, 0u, 2000, 9600));
  TEST_ASSERT_FALSE(modbus_liveness_stuck(0x7FFFFFFFu, 0u, 0u, 2000, 9600));
  TEST_ASSERT_FALSE(modbus_liveness_stuck(UINT32_MAX, 0u, 0u, 0, 115200));
  TEST_ASSERT_FALSE(modbus_liveness_stuck(5u, 0xFFFFF000u, 0u, 2000, 9600));  // across a wrap
}

void test_no_silence_not_stuck(void) {
  TEST_ASSERT_FALSE(modbus_liveness_stuck(12345u, 12345u, 1u, 2000, 9600));
  TEST_ASSERT_FALSE(modbus_liveness_stuck(12345u, 12345u, UINT32_MAX, 0, 115200));
}

/* ------------------------------------------------------------ pending + silence */

void test_default_config_silence_around_limit(void) {
  const uint32_t last = 100000u;
  // 9600 baud, timeout 2000 -> limit 11983
  TEST_ASSERT_FALSE(modbus_liveness_stuck(last + 11982u, last, 1u, 2000, 9600));
  TEST_ASSERT_FALSE(modbus_liveness_stuck(last + 11983u, last, 1u, 2000, 9600));  // at: not stuck
  TEST_ASSERT_TRUE(modbus_liveness_stuck(last + 11984u, last, 1u, 2000, 9600));
}

void test_floor_applies_for_small_timeouts(void) {
  const uint32_t last = 50000u;
  // 115200 baud, timeout 1000 -> 3000 + 99 + 4800 = 7899, floor 10000
  TEST_ASSERT_FALSE(modbus_liveness_stuck(last + 7900u, last, 5u, 1000, 115200));
  TEST_ASSERT_FALSE(modbus_liveness_stuck(last + 10000u, last, 5u, 1000, 115200));
  TEST_ASSERT_TRUE(modbus_liveness_stuck(last + 10001u, last, 5u, 1000, 115200));
  // timeout 0 (eModbus does not wait): still the floor
  TEST_ASSERT_FALSE(modbus_liveness_stuck(last + 10000u, last, 1u, 0, 115200));
  TEST_ASSERT_TRUE(modbus_liveness_stuck(last + 10001u, last, 1u, 0, 115200));
}

void test_slow_baud_worst_legitimate_silence_not_stuck(void) {
  const uint32_t last = 1000u;
  // 1200 baud, timeout 3400, babbling line: longest legitimate silence
  // W = T + F + max(C, I) = 3400 + 9460 + 3000 = 15860 (tripped the old
  // max(3 x T, 10 s) = 10200 rule). New limit 24460.
  TEST_ASSERT_FALSE(modbus_liveness_stuck(last + 10201u, last, 1u, 3400, 1200));
  TEST_ASSERT_FALSE(modbus_liveness_stuck(last + 15860u, last, 1u, 3400, 1200));
  TEST_ASSERT_FALSE(modbus_liveness_stuck(last + 24460u, last, 1u, 3400, 1200));
  TEST_ASSERT_TRUE(modbus_liveness_stuck(last + 24461u, last, 1u, 3400, 1200));
}

void test_large_timeout(void) {
  const uint32_t last = 7u;
  const uint32_t limit = 196605u + 1183u + CI;  // 65535 ms, 9600 baud
  TEST_ASSERT_FALSE(modbus_liveness_stuck(last + 196606u, last, 1u, 65535, 9600));
  TEST_ASSERT_FALSE(modbus_liveness_stuck(last + limit, last, 1u, 65535, 9600));
  TEST_ASSERT_TRUE(modbus_liveness_stuck(last + limit + 1u, last, 1u, 65535, 9600));
}

void test_zero_baud_uses_slowest_sane_rate(void) {
  const uint32_t last = 0u;
  TEST_ASSERT_FALSE(modbus_liveness_stuck(last + 48640u, last, 1u, 2000, 0));
  TEST_ASSERT_TRUE(modbus_liveness_stuck(last + 48641u, last, 1u, 2000, 0));
}

void test_one_baud_long_limit(void) {
  const uint32_t limit = 6000u + 11352000u + CI;  // timeout 2000
  TEST_ASSERT_FALSE(modbus_liveness_stuck(limit, 0u, 1u, 2000, 1));
  TEST_ASSERT_TRUE(modbus_liveness_stuck(limit + 1u, 0u, 1u, 2000, 1));
}

void test_pending_count_does_not_change_the_limit(void) {
  const uint32_t last = 1000u;
  TEST_ASSERT_TRUE(modbus_liveness_stuck(last + 11984u, last, 1u, 2000, 9600));
  TEST_ASSERT_TRUE(modbus_liveness_stuck(last + 11984u, last, 100u, 2000, 9600));
  TEST_ASSERT_TRUE(modbus_liveness_stuck(last + 11984u, last, UINT32_MAX, 2000, 9600));
  TEST_ASSERT_FALSE(modbus_liveness_stuck(last + 11983u, last, UINT32_MAX, 2000, 9600));
}

/* ------------------------------------------------------------ millis() wrap */

void test_silence_across_millis_wrap(void) {
  const uint32_t last = 0xFFFFF000u;  // 4096 ms before the wrap
  // 9600 baud, timeout 2000 -> limit 11983
  TEST_ASSERT_FALSE(modbus_liveness_stuck(last + 11983u, last, 1u, 2000, 9600));  // wrapped now
  TEST_ASSERT_TRUE(modbus_liveness_stuck(last + 11984u, last, 1u, 2000, 9600));
  TEST_ASSERT_TRUE((uint32_t)(last + 11984u) < last);                             // really wrapped
}

void test_progress_stamp_just_after_now_is_out_of_order(void) {
  const uint32_t now = 500000u;
  TEST_ASSERT_FALSE(modbus_liveness_stuck(now, now + 1u, 1u, 2000, 9600));
  TEST_ASSERT_FALSE(modbus_liveness_stuck(now, now + MODBUS_LIVENESS_MAX_SKEW_MS, 1u, 2000, 9600));
  // Farther ahead it reads as a silence of almost 2^32 ms.
  TEST_ASSERT_TRUE(modbus_liveness_stuck(now, now + MODBUS_LIVENESS_MAX_SKEW_MS + 1u, 1u, 2000, 9600));
  // Out of order across the wrap.
  TEST_ASSERT_FALSE(modbus_liveness_stuck(0xFFFFFFF0u, 0x10u, 1u, 2000, 9600));
}

void test_clamped_limit_still_detects_huge_silence(void) {
  // Limit 2^31 - 1: a silence of 2^31 ms (pending all along) is stuck.
  TEST_ASSERT_FALSE(modbus_liveness_stuck(0x7FFFFFFFu, 0u, 1u, UINT32_MAX, 1));
  TEST_ASSERT_TRUE(modbus_liveness_stuck(0x80000000u, 0u, 1u, UINT32_MAX, 1));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_callback_and_idle_terms);
  RUN_TEST(test_frame_ms_common_baud_rates);
  RUN_TEST(test_frame_ms_extreme_baud_rates);
  RUN_TEST(test_frame_ms_zero_baud_uses_slowest_sane_rate);
  RUN_TEST(test_limit_default_config_near_floor);
  RUN_TEST(test_limit_floor_for_short_timeouts);
  RUN_TEST(test_limit_grows_with_timeout_and_slow_baud);
  RUN_TEST(test_limit_zero_baud_as_slowest_sane_rate);
  RUN_TEST(test_limit_one_baud_without_overflow);
  RUN_TEST(test_idle_bus_never_stuck);
  RUN_TEST(test_no_silence_not_stuck);
  RUN_TEST(test_default_config_silence_around_limit);
  RUN_TEST(test_floor_applies_for_small_timeouts);
  RUN_TEST(test_slow_baud_worst_legitimate_silence_not_stuck);
  RUN_TEST(test_large_timeout);
  RUN_TEST(test_zero_baud_uses_slowest_sane_rate);
  RUN_TEST(test_one_baud_long_limit);
  RUN_TEST(test_pending_count_does_not_change_the_limit);
  RUN_TEST(test_silence_across_millis_wrap);
  RUN_TEST(test_progress_stamp_just_after_now_is_out_of_order);
  RUN_TEST(test_clamped_limit_still_detects_huge_silence);
  return UNITY_END();
}
