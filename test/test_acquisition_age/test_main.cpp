// Host-side tests for the acquisition value age limit (acquisition_age, ISS-043).
// Run with:  pio test -e native -f test_acquisition_age

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <unity.h>

#include "acquisition_age.h"

void setUp(void) {}
void tearDown(void) {}

/* ---------------------------------------------------------- max age */

void test_max_age_default_scan_is_three_intervals(void) {
  // Default config: 10 s scan, 2 s Modbus timeout, a few tags.
  TEST_ASSERT_EQUAL_UINT32(30000u, acquisition_max_age_ms(10000u, 4u, 2000u));
  TEST_ASSERT_EQUAL_UINT32(30000u, acquisition_max_age_ms(10000u, 0u, 2000u));
}

void test_max_age_small_interval_uses_floor(void) {
  TEST_ASSERT_EQUAL_UINT32(10000u, acquisition_max_age_ms(1000u, 2u, 2000u));
  TEST_ASSERT_EQUAL_UINT32(10000u, acquisition_max_age_ms(1u, 0u, 0u));
  TEST_ASSERT_EQUAL_UINT32(10000u, acquisition_max_age_ms(0u, 0u, 0u));
}

void test_max_age_floor_boundary(void) {
  // 3 x 3333 = 9999 -> floor; 3 x 3334 = 10002 -> three intervals.
  TEST_ASSERT_EQUAL_UINT32(10000u, acquisition_max_age_ms(3333u, 0u, 0u));
  TEST_ASSERT_EQUAL_UINT32(10002u, acquisition_max_age_ms(3334u, 0u, 0u));
}

void test_max_age_many_tags_busy_bus_term_wins(void) {
  // (20 tags + 1) x 2 s timeout + 1 s scan = 43 s > 3 s and > 10 s.
  TEST_ASSERT_EQUAL_UINT32(43000u, acquisition_max_age_ms(1000u, 20u, 2000u));
}

void test_max_age_slow_timeout_busy_bus_term_wins(void) {
  // (10 tags + 1) x 5 s + 10 s = 65 s > 30 s.
  TEST_ASSERT_EQUAL_UINT32(65000u, acquisition_max_age_ms(10000u, 10u, 5000u));
}

void test_max_age_terms_equal(void) {
  // 3 x 5 s = 15 s = (4 + 1) x 2 s + 5 s.
  TEST_ASSERT_EQUAL_UINT32(15000u, acquisition_max_age_ms(5000u, 4u, 2000u));
  // One more tag: the busy-bus term is 1 timeout longer.
  TEST_ASSERT_EQUAL_UINT32(17000u, acquisition_max_age_ms(5000u, 5u, 2000u));
}

void test_max_age_zero_timeout_is_interval_term_only(void) {
  TEST_ASSERT_EQUAL_UINT32(30000u, acquisition_max_age_ms(10000u, 100u, 0u));
}

void test_max_age_counts_one_timeout_margin(void) {
  // No Modbus tags: still one timeout of margin (a pending write).
  TEST_ASSERT_EQUAL_UINT32(75535u, acquisition_max_age_ms(10000u, 0u, 65535u));
  TEST_ASSERT_EQUAL_UINT32(30000u, acquisition_max_age_ms(10000u, 0u, 2000u));
  // 65535 + 1 tags: the +1 does not wrap the uint16 count.
  TEST_ASSERT_EQUAL_UINT32(65536u, acquisition_max_age_ms(0u, UINT16_MAX, 1u));
}

void test_max_age_three_intervals_beyond_uint32_saturates(void) {
  // 3 x 1.5e9 = 4.5e9: a 32-bit product would wrap to 205032704.
  TEST_ASSERT_EQUAL_UINT32(ACQUISITION_MAX_AGE_LIMIT_MS, acquisition_max_age_ms(1500000000u, 0u, 0u));
  TEST_ASSERT_EQUAL_UINT32(ACQUISITION_MAX_AGE_LIMIT_MS, acquisition_max_age_ms(UINT32_MAX, 0u, 0u));
  TEST_ASSERT_EQUAL_UINT32(ACQUISITION_MAX_AGE_LIMIT_MS,
                           acquisition_max_age_ms(UINT32_MAX, UINT16_MAX, UINT32_MAX));
}

void test_max_age_limit_boundary(void) {
  // 3 x 715827882 = 2147483646, just below the limit: kept.
  TEST_ASSERT_EQUAL_UINT32(2147483646u, acquisition_max_age_ms(715827882u, 0u, 0u));
  // 3 x 715827883 = 2147483649: clamped.
  TEST_ASSERT_EQUAL_UINT32(ACQUISITION_MAX_AGE_LIMIT_MS, acquisition_max_age_ms(715827883u, 0u, 0u));
}

void test_max_age_busy_bus_term_beyond_uint32_saturates(void) {
  // 65536 x 65535 + 1000 = 4294902760: fits in uint32 but above the limit.
  TEST_ASSERT_EQUAL_UINT32(ACQUISITION_MAX_AGE_LIMIT_MS, acquisition_max_age_ms(1000u, 65535u, 65535u));
  // 65536 x 100000 = 6.5e9: a 32-bit product would wrap.
  TEST_ASSERT_EQUAL_UINT32(ACQUISITION_MAX_AGE_LIMIT_MS, acquisition_max_age_ms(1000u, 65535u, 100000u));
  // (1 + 1) x 1073741323 + 1000 = 2147483646, just below the limit: kept.
  TEST_ASSERT_EQUAL_UINT32(2147483646u, acquisition_max_age_ms(1000u, 1u, 1073741323u));
  // (1 + 1) x 1073741324 + 1000 = 2147483648: clamped.
  TEST_ASSERT_EQUAL_UINT32(ACQUISITION_MAX_AGE_LIMIT_MS, acquisition_max_age_ms(1000u, 1u, 1073741324u));
}

/* ---------------------------------------------------------- stale */

void test_stale_exact_boundary_is_not_stale(void) {
  TEST_ASSERT_FALSE(acquisition_value_stale(40000u, 10000u, 30000u));  // exactly 30 s
  TEST_ASSERT_TRUE(acquisition_value_stale(40001u, 10000u, 30000u));   // 30 s + 1 ms
}

void test_stale_fresh_value_is_not_stale(void) {
  TEST_ASSERT_FALSE(acquisition_value_stale(5000u, 5000u, 30000u));  // age 0
  TEST_ASSERT_FALSE(acquisition_value_stale(15000u, 5000u, 30000u));
}

void test_stale_across_millis_wrap(void) {
  uint32_t last = 0xFFFFF000u;  // 4096 ms before the wrap
  TEST_ASSERT_FALSE(acquisition_value_stale(0x00001000u, last, 10000u));  // age 8192 ms
  TEST_ASSERT_FALSE(acquisition_value_stale(last + 10000u, last, 10000u));  // wrapped, exactly max
  TEST_ASSERT_TRUE(acquisition_value_stale(last + 10001u, last, 10000u));   // wrapped, max + 1
  TEST_ASSERT_TRUE(acquisition_value_stale(0x00100000u, last, 30000u));     // ~1 min after wrap
}

void test_stale_last_good_at_zero(void) {
  TEST_ASSERT_FALSE(acquisition_value_stale(10000u, 0u, 10000u));
  TEST_ASSERT_TRUE(acquisition_value_stale(10001u, 0u, 10000u));
}

void test_stale_with_limit_age(void) {
  TEST_ASSERT_FALSE(acquisition_value_stale(ACQUISITION_MAX_AGE_LIMIT_MS, 0u, ACQUISITION_MAX_AGE_LIMIT_MS));
  TEST_ASSERT_TRUE(acquisition_value_stale(ACQUISITION_MAX_AGE_LIMIT_MS + 1u, 0u,
                                           ACQUISITION_MAX_AGE_LIMIT_MS));
  // Same across a wrap.
  TEST_ASSERT_TRUE(acquisition_value_stale(100u, 100u - ACQUISITION_MAX_AGE_LIMIT_MS - 1u,
                                           ACQUISITION_MAX_AGE_LIMIT_MS));
}

void test_stale_last_good_after_now_reads_as_stale(void) {
  // Not expected (one task writes both), documented: reads as ~2^32 ms old.
  TEST_ASSERT_TRUE(acquisition_value_stale(1000u, 1001u, ACQUISITION_MAX_AGE_LIMIT_MS));
}

/* ---------------------------------------------------------- expiry tracker */

void test_expiry_empty_is_never_due(void) {
  static acquisition_expiry_t z;  // static: zero-initialised = empty
  TEST_ASSERT_FALSE(acquisition_expiry_due(&z, 0u, 0u));
  TEST_ASSERT_FALSE(acquisition_expiry_due(&z, UINT32_MAX, 10000u));
}

void test_expiry_first_good_read_arms_at_its_time(void) {
  acquisition_expiry_t e = {};
  acquisition_expiry_note(&e, 5000u, 5000u);
  TEST_ASSERT_TRUE(e.armed);
  TEST_ASSERT_EQUAL_UINT32(5000u, e.oldestMs);
  TEST_ASSERT_FALSE(acquisition_expiry_due(&e, 35000u, 30000u));  // exactly max age
  TEST_ASSERT_TRUE(acquisition_expiry_due(&e, 35001u, 30000u));
}

void test_expiry_newer_good_read_keeps_oldest(void) {
  acquisition_expiry_t e = {};
  acquisition_expiry_note(&e, 5000u, 5000u);
  acquisition_expiry_note(&e, 9000u, 9000u);
  TEST_ASSERT_EQUAL_UINT32(5000u, e.oldestMs);
  // Due when the oldest could be stale (the check then rebuilds the tracker).
  TEST_ASSERT_TRUE(acquisition_expiry_due(&e, 35001u, 30000u));
}

void test_expiry_rebuild_takes_the_oldest_in_any_order(void) {
  acquisition_expiry_t e = {};
  acquisition_expiry_note(&e, 1000u, 1000u);
  // Full check at 20000: clear, then note the still-valid values out of order.
  acquisition_expiry_clear(&e);
  TEST_ASSERT_FALSE(e.armed);
  acquisition_expiry_note(&e, 15000u, 20000u);
  acquisition_expiry_note(&e, 8000u, 20000u);
  acquisition_expiry_note(&e, 12000u, 20000u);
  TEST_ASSERT_EQUAL_UINT32(8000u, e.oldestMs);
  TEST_ASSERT_FALSE(acquisition_expiry_due(&e, 38000u, 30000u));
  TEST_ASSERT_TRUE(acquisition_expiry_due(&e, 38001u, 30000u));
}

void test_expiry_cleared_with_no_valid_value_is_not_due(void) {
  acquisition_expiry_t e = {};
  acquisition_expiry_note(&e, 1000u, 1000u);
  acquisition_expiry_clear(&e);  // full check found every value stale or invalid
  TEST_ASSERT_FALSE(acquisition_expiry_due(&e, 1000000u, 30000u));
  acquisition_expiry_note(&e, 2000000u, 2000000u);  // next good read re-arms
  TEST_ASSERT_TRUE(acquisition_expiry_due(&e, 2030001u, 30000u));
}

void test_expiry_across_millis_wrap(void) {
  acquisition_expiry_t e = {};
  uint32_t old = 0xFFFFF000u;  // before the wrap
  acquisition_expiry_note(&e, 0x00000800u, 0x00001000u);  // after the wrap, younger
  acquisition_expiry_note(&e, old, 0x00001000u);          // older across the wrap
  TEST_ASSERT_EQUAL_HEX32(old, e.oldestMs);
  acquisition_expiry_note(&e, 0x00000F00u, 0x00001000u);  // younger: kept old
  TEST_ASSERT_EQUAL_HEX32(old, e.oldestMs);
  TEST_ASSERT_FALSE(acquisition_expiry_due(&e, old + 10000u, 10000u));
  TEST_ASSERT_TRUE(acquisition_expiry_due(&e, old + 10001u, 10000u));
}

void test_expiry_null_is_safe_and_due(void) {
  acquisition_expiry_clear(NULL);
  acquisition_expiry_note(NULL, 1u, 1u);
  TEST_ASSERT_TRUE(acquisition_expiry_due(NULL, 0u, 30000u));
}

/* ---------------------------------------------------------- expire one tag */

static tag_runtime_t valid_tag(uint32_t lastGoodMs) {
  tag_runtime_t rt;
  memset(&rt, 0, sizeof(rt));
  rt.valid = true;
  rt.changed = true;
  rt.timestamp = lastGoodMs;
  rt.value.u16v = 42u;
  return rt;
}

void test_expire_tag_fresh_value_is_tracked(void) {
  acquisition_expiry_t e = {};
  tag_runtime_t rt = valid_tag(1000u);
  TEST_ASSERT_FALSE(acquisition_expire_tag(&rt, &e, 11000u, 10000u));  // exactly max age
  TEST_ASSERT_TRUE(rt.valid);
  TEST_ASSERT_TRUE(e.armed);
  TEST_ASSERT_EQUAL_UINT32(1000u, e.oldestMs);
}

void test_expire_tag_stale_value_invalidated_rest_kept(void) {
  acquisition_expiry_t e = {};
  tag_runtime_t rt = valid_tag(1000u);
  TEST_ASSERT_TRUE(acquisition_expire_tag(&rt, &e, 11001u, 10000u));
  TEST_ASSERT_FALSE(rt.valid);
  TEST_ASSERT_EQUAL_UINT32(1000u, rt.timestamp);
  TEST_ASSERT_EQUAL_UINT16(42u, rt.value.u16v);
  TEST_ASSERT_TRUE(rt.changed);
  TEST_ASSERT_FALSE(e.armed);  // an invalid value is not tracked
}

void test_expire_tag_invalid_value_untouched(void) {
  acquisition_expiry_t e = {};
  tag_runtime_t rt = valid_tag(1000u);
  rt.valid = false;
  TEST_ASSERT_FALSE(acquisition_expire_tag(&rt, &e, 50000u, 10000u));
  TEST_ASSERT_FALSE(rt.valid);
  TEST_ASSERT_FALSE(e.armed);
}

void test_expire_tag_null_safe(void) {
  acquisition_expiry_t e = {};
  TEST_ASSERT_FALSE(acquisition_expire_tag(NULL, &e, 1u, 1u));
  tag_runtime_t rt = valid_tag(1000u);
  TEST_ASSERT_FALSE(acquisition_expire_tag(&rt, NULL, 2000u, 10000u));  // fresh, not tracked
  TEST_ASSERT_TRUE(acquisition_expire_tag(&rt, NULL, 20000u, 10000u));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_max_age_default_scan_is_three_intervals);
  RUN_TEST(test_max_age_small_interval_uses_floor);
  RUN_TEST(test_max_age_floor_boundary);
  RUN_TEST(test_max_age_many_tags_busy_bus_term_wins);
  RUN_TEST(test_max_age_slow_timeout_busy_bus_term_wins);
  RUN_TEST(test_max_age_terms_equal);
  RUN_TEST(test_max_age_zero_timeout_is_interval_term_only);
  RUN_TEST(test_max_age_counts_one_timeout_margin);
  RUN_TEST(test_max_age_three_intervals_beyond_uint32_saturates);
  RUN_TEST(test_max_age_limit_boundary);
  RUN_TEST(test_max_age_busy_bus_term_beyond_uint32_saturates);
  RUN_TEST(test_stale_exact_boundary_is_not_stale);
  RUN_TEST(test_stale_fresh_value_is_not_stale);
  RUN_TEST(test_stale_across_millis_wrap);
  RUN_TEST(test_stale_last_good_at_zero);
  RUN_TEST(test_stale_with_limit_age);
  RUN_TEST(test_stale_last_good_after_now_reads_as_stale);
  RUN_TEST(test_expiry_empty_is_never_due);
  RUN_TEST(test_expiry_first_good_read_arms_at_its_time);
  RUN_TEST(test_expiry_newer_good_read_keeps_oldest);
  RUN_TEST(test_expiry_rebuild_takes_the_oldest_in_any_order);
  RUN_TEST(test_expiry_cleared_with_no_valid_value_is_not_due);
  RUN_TEST(test_expiry_across_millis_wrap);
  RUN_TEST(test_expiry_null_is_safe_and_due);
  RUN_TEST(test_expire_tag_fresh_value_is_tracked);
  RUN_TEST(test_expire_tag_stale_value_invalidated_rest_kept);
  RUN_TEST(test_expire_tag_invalid_value_untouched);
  RUN_TEST(test_expire_tag_null_safe);
  return UNITY_END();
}
