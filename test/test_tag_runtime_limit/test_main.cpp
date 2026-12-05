// Host-side tests for the tag runtime log rate limiter (tag_runtime_limit, ISS-005).
// Run with:  pio test -e native -f test_tag_runtime_limit

#include <stdint.h>
#include <unity.h>

#include "tag_runtime_limit.h"

static tag_runtime_limit_t lim;

void setUp(void) { lim = tag_runtime_limit_t(); }
void tearDown(void) {}

static uint32_t take_reported(uint32_t now, uint32_t interval) {
  uint32_t suppressed = 0xDEADBEEFu;
  TEST_ASSERT_TRUE(tag_runtime_limit_take(&lim, now, interval, &suppressed));
  return suppressed;
}

static void take_suppressed(uint32_t now, uint32_t interval) {
  uint32_t suppressed = 0xDEADBEEFu;
  TEST_ASSERT_FALSE(tag_runtime_limit_take(&lim, now, interval, &suppressed));
  TEST_ASSERT_EQUAL_HEX32(0xDEADBEEFu, suppressed);  // not written when suppressed
}

void test_first_event_is_reported_with_zero_suppressed(void) {
  static tag_runtime_limit_t z;  // static: zero-initialised, no init call
  uint32_t suppressed = 99u;
  TEST_ASSERT_TRUE(tag_runtime_limit_take(&z, 0u, 10000u, &suppressed));
  TEST_ASSERT_EQUAL_UINT32(0u, suppressed);
}

void test_first_event_is_reported_at_any_time(void) {
  TEST_ASSERT_EQUAL_UINT32(0u, take_reported(5u, 10000u));
}

void test_event_within_interval_is_suppressed(void) {
  take_reported(1000u, 10000u);
  take_suppressed(1001u, 10000u);
  take_suppressed(10999u, 10000u);  // interval - 1 after the report
}

void test_event_at_exactly_interval_is_reported(void) {
  take_reported(1000u, 10000u);
  TEST_ASSERT_EQUAL_UINT32(0u, take_reported(11000u, 10000u));
}

void test_report_carries_count_of_suppressed_events_then_restarts(void) {
  take_reported(0u, 10000u);
  take_suppressed(100u, 10000u);
  take_suppressed(200u, 10000u);
  take_suppressed(300u, 10000u);
  TEST_ASSERT_EQUAL_UINT32(3u, take_reported(10000u, 10000u));
  take_suppressed(10001u, 10000u);
  TEST_ASSERT_EQUAL_UINT32(1u, take_reported(20000u, 10000u));
}

void test_interval_is_measured_from_last_report_not_last_event(void) {
  take_reported(0u, 10000u);
  take_suppressed(9000u, 10000u);
  // 10 s after the report (but only 1 s after the last event): reported.
  TEST_ASSERT_EQUAL_UINT32(1u, take_reported(10000u, 10000u));
}

void test_zero_interval_reports_every_event(void) {
  take_reported(0u, 0u);
  TEST_ASSERT_EQUAL_UINT32(0u, take_reported(0u, 0u));
  TEST_ASSERT_EQUAL_UINT32(0u, take_reported(1u, 0u));
}

void test_millis_wrap_between_events_is_handled(void) {
  take_reported(UINT32_MAX - 999u, 10000u);   // 1000 ms before the wrap
  take_suppressed(5000u, 10000u);             // 6001 ms later, after the wrap
  TEST_ASSERT_EQUAL_UINT32(1u, take_reported(9000u, 10000u));  // 10001 ms later
}

// Two waiters read millis() before the spinlock and enter it in the other
// order: the second one carries a time a few ms before the last report.
void test_event_read_before_last_report_is_suppressed(void) {
  take_reported(1000u, 10000u);
  take_suppressed(997u, 10000u);   // 3 ms before the report: within the interval
  TEST_ASSERT_EQUAL_UINT32(1000u, lim.lastReportMs);
}

void test_event_read_before_last_report_does_not_move_it_backwards(void) {
  take_reported(1000u, 10000u);
  take_suppressed(997u, 10000u);
  take_suppressed(10999u, 10000u);  // still measured from 1000, not from 997
  TEST_ASSERT_EQUAL_UINT32(2u, take_reported(11000u, 10000u));
  TEST_ASSERT_EQUAL_UINT32(11000u, lim.lastReportMs);
}

void test_event_read_before_last_report_across_millis_wrap_is_suppressed(void) {
  take_reported(2u, 10000u);                // just after the wrap
  take_suppressed(UINT32_MAX - 2u, 10000u);  // 5 ms earlier, before the wrap
  TEST_ASSERT_EQUAL_UINT32(2u, lim.lastReportMs);
  TEST_ASSERT_EQUAL_UINT32(1u, take_reported(10002u, 10000u));
}

void test_event_at_max_skew_before_last_report_is_suppressed(void) {
  take_reported(100000u, 10000u);
  take_suppressed(100000u - TAG_RUNTIME_LIMIT_MAX_SKEW_MS, 10000u);
  TEST_ASSERT_EQUAL_UINT32(100000u, lim.lastReportMs);
}

void test_zero_interval_reports_out_of_order_event_without_moving_last_report(void) {
  take_reported(1000u, 0u);
  TEST_ASSERT_EQUAL_UINT32(0u, take_reported(997u, 0u));
  TEST_ASSERT_EQUAL_UINT32(1000u, lim.lastReportMs);
}

// Farther back than the skew window it is a forward gap of almost 2^32 ms
// (49.7 days without a report), not an out-of-order caller: reported. A plain
// signed compare would suppress every event for up to 24.8 days here.
void test_event_far_before_last_report_is_a_long_gap_and_reported(void) {
  take_reported(0u, 10000u);
  take_suppressed(5000u, 10000u);
  uint32_t longGap = 0u - TAG_RUNTIME_LIMIT_MAX_SKEW_MS - 1u;
  TEST_ASSERT_EQUAL_UINT32(1u, take_reported(longGap, 10000u));
  TEST_ASSERT_EQUAL_UINT32(longGap, lim.lastReportMs);
}

void test_gap_of_half_the_millis_range_is_reported(void) {
  take_reported(0u, 10000u);
  TEST_ASSERT_EQUAL_UINT32(0u, take_reported(0x80000000u, 10000u));  // 24.8 days later
  TEST_ASSERT_EQUAL_UINT32(0x80000000u, lim.lastReportMs);
}

void test_suppressed_count_saturates(void) {
  take_reported(0u, 10000u);
  lim.suppressed = UINT32_MAX - 1u;
  take_suppressed(1u, 10000u);
  TEST_ASSERT_EQUAL_UINT32(UINT32_MAX, lim.suppressed);
  take_suppressed(2u, 10000u);
  TEST_ASSERT_EQUAL_UINT32(UINT32_MAX, lim.suppressed);
  TEST_ASSERT_EQUAL_UINT32(UINT32_MAX, take_reported(10000u, 10000u));
}

void test_null_suppressed_out_is_allowed(void) {
  TEST_ASSERT_TRUE(tag_runtime_limit_take(&lim, 0u, 10000u, NULL));
  TEST_ASSERT_FALSE(tag_runtime_limit_take(&lim, 1u, 10000u, NULL));
  TEST_ASSERT_TRUE(tag_runtime_limit_take(&lim, 10000u, 10000u, NULL));
}

void test_null_limiter_reports_every_event(void) {
  uint32_t suppressed = 99u;
  TEST_ASSERT_TRUE(tag_runtime_limit_take(NULL, 0u, 10000u, &suppressed));
  TEST_ASSERT_EQUAL_UINT32(0u, suppressed);
  TEST_ASSERT_TRUE(tag_runtime_limit_take(NULL, 1u, 10000u, NULL));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_first_event_is_reported_with_zero_suppressed);
  RUN_TEST(test_first_event_is_reported_at_any_time);
  RUN_TEST(test_event_within_interval_is_suppressed);
  RUN_TEST(test_event_at_exactly_interval_is_reported);
  RUN_TEST(test_report_carries_count_of_suppressed_events_then_restarts);
  RUN_TEST(test_interval_is_measured_from_last_report_not_last_event);
  RUN_TEST(test_zero_interval_reports_every_event);
  RUN_TEST(test_millis_wrap_between_events_is_handled);
  RUN_TEST(test_event_read_before_last_report_is_suppressed);
  RUN_TEST(test_event_read_before_last_report_does_not_move_it_backwards);
  RUN_TEST(test_event_read_before_last_report_across_millis_wrap_is_suppressed);
  RUN_TEST(test_event_at_max_skew_before_last_report_is_suppressed);
  RUN_TEST(test_zero_interval_reports_out_of_order_event_without_moving_last_report);
  RUN_TEST(test_event_far_before_last_report_is_a_long_gap_and_reported);
  RUN_TEST(test_gap_of_half_the_millis_range_is_reported);
  RUN_TEST(test_suppressed_count_saturates);
  RUN_TEST(test_null_suppressed_out_is_allowed);
  RUN_TEST(test_null_limiter_reports_every_event);
  return UNITY_END();
}
