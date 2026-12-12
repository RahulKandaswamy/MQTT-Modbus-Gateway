// Host-side unit tests for the write result log (ISS-009): written values in
// reply order, a per-tag burst limit, and the rule that a failed write is
// never the silent last event of a tag (next line or flush reports it).
// Run with:  pio test -e native -f test_modbus_write_log

#include <stdint.h>
#include <string.h>
#include <unity.h>

#include "modbus_write_log.h"

void setUp(void) {}
void tearDown(void) {}

static modbus_write_value_t u16val(uint16_t x) {
  modbus_write_value_t v;
  memset(&v, 0, sizeof(v));
  v.known = true;
  v.type = TAG_UINT16;
  v.v.u16 = x;
  return v;
}

static modbus_write_line_t fail_at(modbus_write_log_t* s, uint32_t tag, uint32_t now) {
  modbus_write_value_t v = u16val(1);
  return modbus_write_log_result(s, tag, true, &v, 0x03, false, now);
}

static modbus_write_line_t ok_at(modbus_write_log_t* s, uint32_t tag, uint32_t now) {
  modbus_write_value_t v = u16val(0);
  return modbus_write_log_result(s, tag, false, &v, 0, false, now);
}

/* ------------------------------------------------------------ line limit */

void test_operator_rate_never_suppressed(void) {
  // The review scenario: fail, confirm, fail within one second: all logged.
  modbus_write_log_t s = {};
  TEST_ASSERT_TRUE(fail_at(&s, 7u, 0u).log);
  TEST_ASSERT_TRUE(ok_at(&s, 7u, 300u).log);
  modbus_write_line_t l = fail_at(&s, 7u, 600u);
  TEST_ASSERT_TRUE(l.log);
  TEST_ASSERT_EQUAL_UINT32(0u, l.notLoggedFail);
  TEST_ASSERT_EQUAL_UINT32(0u, l.notLoggedOk);
}

void test_burst_then_suppressed_then_new_window(void) {
  modbus_write_log_t s = {};
  for (uint32_t i = 0; i < MODBUS_WRITE_LOG_BURST; i++) {
    TEST_ASSERT_TRUE(ok_at(&s, 1u, 1000u + i).log);
  }
  TEST_ASSERT_FALSE(ok_at(&s, 1u, 1100u).log);
  TEST_ASSERT_FALSE(ok_at(&s, 1u, 1999u).log);
  modbus_write_line_t l = ok_at(&s, 1u, 2000u);  // window of 1000 ms ended
  TEST_ASSERT_TRUE(l.log);
  TEST_ASSERT_EQUAL_UINT32(2u, l.notLoggedOk);
  TEST_ASSERT_EQUAL_UINT32(0u, l.notLoggedFail);
  TEST_ASSERT_FALSE(l.lastNotLoggedFailed);
}

void test_burst_is_per_tag(void) {
  modbus_write_log_t s = {};
  for (uint32_t i = 0; i < MODBUS_WRITE_LOG_BURST; i++) TEST_ASSERT_TRUE(fail_at(&s, 1u, 10u).log);
  TEST_ASSERT_FALSE(fail_at(&s, 1u, 11u).log);
  TEST_ASSERT_TRUE(fail_at(&s, 2u, 12u).log);
}

void test_suppressed_last_failure_is_flushed(void) {
  // Fail (logged) x BURST, one more fail within the interval (left out), then
  // nothing: the flush must report it once the window has ended.
  modbus_write_log_t s = {};
  for (uint32_t i = 0; i < MODBUS_WRITE_LOG_BURST; i++) TEST_ASSERT_TRUE(fail_at(&s, 9u, 100u).log);
  modbus_write_value_t v = u16val(42);
  TEST_ASSERT_FALSE(modbus_write_log_result(&s, 9u, true, &v, 0xE0, false, 500u).log);

  modbus_write_flush_t f;
  TEST_ASSERT_FALSE(modbus_write_log_take_flush(&s, 1099u, &f));  // window still open
  TEST_ASSERT_TRUE(modbus_write_log_take_flush(&s, 1100u, &f));
  TEST_ASSERT_EQUAL_UINT32(9u, f.tagId);
  TEST_ASSERT_EQUAL_UINT32(1u, f.notLoggedFail);
  TEST_ASSERT_EQUAL_UINT32(0u, f.notLoggedOk);
  TEST_ASSERT_TRUE(f.lastNotLoggedFailed);
  TEST_ASSERT_TRUE(f.failValue.known);
  TEST_ASSERT_EQUAL_UINT16(42u, f.failValue.v.u16);
  TEST_ASSERT_EQUAL_HEX8(0xE0, f.failCode);
  TEST_ASSERT_FALSE(f.failIsDecode);
  // Reported once.
  TEST_ASSERT_FALSE(modbus_write_log_take_flush(&s, 5000u, &f));
}

void test_fail_confirm_fail_suppressed_next_line_says_so(void) {
  // Fill the burst, then: confirmed (left out), failed (left out). The next
  // line, even a confirmation, must say the last one left out failed.
  modbus_write_log_t s = {};
  for (uint32_t i = 0; i < MODBUS_WRITE_LOG_BURST; i++) TEST_ASSERT_TRUE(fail_at(&s, 3u, 0u).log);
  TEST_ASSERT_FALSE(ok_at(&s, 3u, 300u).log);
  TEST_ASSERT_FALSE(fail_at(&s, 3u, 600u).log);
  modbus_write_line_t l = ok_at(&s, 3u, 1000u);
  TEST_ASSERT_TRUE(l.log);
  TEST_ASSERT_EQUAL_UINT32(1u, l.notLoggedFail);
  TEST_ASSERT_EQUAL_UINT32(1u, l.notLoggedOk);
  TEST_ASSERT_TRUE(l.lastNotLoggedFailed);
  // The counts were handed over: no flush afterwards.
  modbus_write_flush_t f;
  TEST_ASSERT_FALSE(modbus_write_log_take_flush(&s, 9000u, &f));
}

void test_fail_then_confirm_suppressed_last_is_confirmed(void) {
  modbus_write_log_t s = {};
  for (uint32_t i = 0; i < MODBUS_WRITE_LOG_BURST; i++) TEST_ASSERT_TRUE(ok_at(&s, 3u, 0u).log);
  TEST_ASSERT_FALSE(fail_at(&s, 3u, 100u).log);
  TEST_ASSERT_FALSE(ok_at(&s, 3u, 200u).log);
  // The failure is still flushed (it was hidden), with the last kind.
  modbus_write_flush_t f;
  TEST_ASSERT_TRUE(modbus_write_log_take_flush(&s, 1000u, &f));
  TEST_ASSERT_EQUAL_UINT32(1u, f.notLoggedFail);
  TEST_ASSERT_EQUAL_UINT32(1u, f.notLoggedOk);
  TEST_ASSERT_FALSE(f.lastNotLoggedFailed);
}

void test_only_confirmations_hidden_not_flushed(void) {
  modbus_write_log_t s = {};
  for (uint32_t i = 0; i < MODBUS_WRITE_LOG_BURST + 3u; i++) (void)ok_at(&s, 4u, 0u);
  modbus_write_flush_t f;
  TEST_ASSERT_FALSE(modbus_write_log_take_flush(&s, 10000u, &f));
}

void test_flush_line_starts_new_window(void) {
  modbus_write_log_t s = {};
  for (uint32_t i = 0; i < MODBUS_WRITE_LOG_BURST + 1u; i++) (void)fail_at(&s, 5u, 0u);
  modbus_write_flush_t f;
  TEST_ASSERT_TRUE(modbus_write_log_take_flush(&s, 2000u, &f));
  // The flush counted as one line of the new window: BURST - 1 more fit.
  for (uint32_t i = 0; i + 1u < MODBUS_WRITE_LOG_BURST; i++) TEST_ASSERT_TRUE(fail_at(&s, 5u, 2001u).log);
  TEST_ASSERT_FALSE(fail_at(&s, 5u, 2002u).log);
}

void test_flush_round_robin_over_tags(void) {
  modbus_write_log_t s = {};
  for (uint32_t t = 1; t <= 2; t++) {
    for (uint32_t i = 0; i < MODBUS_WRITE_LOG_BURST + 1u; i++) (void)fail_at(&s, t, 0u);
  }
  modbus_write_flush_t f1, f2, f3;
  TEST_ASSERT_TRUE(modbus_write_log_take_flush(&s, 1000u, &f1));
  TEST_ASSERT_TRUE(modbus_write_log_take_flush(&s, 1000u, &f2));
  TEST_ASSERT_NOT_EQUAL(f1.tagId, f2.tagId);
  TEST_ASSERT_FALSE(modbus_write_log_take_flush(&s, 1000u, &f3));
}

void test_slot_with_hidden_failure_never_evicted(void) {
  modbus_write_log_t s = {};
  // Every slot holds a hidden failure.
  for (uint32_t t = 0; t < MODBUS_WRITE_LOG_SLOTS; t++) {
    for (uint32_t i = 0; i < MODBUS_WRITE_LOG_BURST + 1u; i++) (void)fail_at(&s, 100u + t, 0u);
  }
  // A new tag finds no slot: logged without limit, never hidden.
  for (uint32_t i = 0; i < MODBUS_WRITE_LOG_BURST + 3u; i++) TEST_ASSERT_TRUE(fail_at(&s, 999u, 1u).log);
  // All the hidden failures still come out.
  modbus_write_flush_t f;
  uint32_t n = 0;
  while (modbus_write_log_take_flush(&s, 2000u, &f)) n++;
  TEST_ASSERT_EQUAL_UINT32(MODBUS_WRITE_LOG_SLOTS, n);
}

void test_slot_without_hidden_failure_reused(void) {
  modbus_write_log_t s = {};
  for (uint32_t t = 0; t < MODBUS_WRITE_LOG_SLOTS; t++) TEST_ASSERT_TRUE(ok_at(&s, 100u + t, t).log);
  // A new tag takes the oldest slot (tag 100) and is limited normally.
  for (uint32_t i = 0; i < MODBUS_WRITE_LOG_BURST; i++) TEST_ASSERT_TRUE(fail_at(&s, 500u, 50u).log);
  TEST_ASSERT_FALSE(fail_at(&s, 500u, 51u).log);
}

void test_millis_wrap(void) {
  modbus_write_log_t s = {};
  for (uint32_t i = 0; i < MODBUS_WRITE_LOG_BURST; i++) (void)fail_at(&s, 1u, 0xFFFFFF00u);
  TEST_ASSERT_FALSE(fail_at(&s, 1u, 0x00000010u).log);  // 272 ms later
  modbus_write_flush_t f;
  TEST_ASSERT_FALSE(modbus_write_log_take_flush(&s, 0x00000010u, &f));
  TEST_ASSERT_TRUE(modbus_write_log_take_flush(&s, 0x00000400u, &f));
}

void test_null_state_logs(void) {
  modbus_write_line_t l = modbus_write_log_result(NULL, 1u, true, NULL, 0, false, 0u);
  TEST_ASSERT_TRUE(l.log);
  TEST_ASSERT_EQUAL_UINT32(0u, l.notLoggedFail);
  modbus_write_flush_t f;
  TEST_ASSERT_FALSE(modbus_write_log_take_flush(NULL, 0u, &f));
  modbus_write_log_t s = {};
  TEST_ASSERT_FALSE(modbus_write_log_take_flush(&s, 0u, NULL));
}

/* ------------------------------------------------------------ written values */

void test_values_in_reply_order(void) {
  modbus_write_values_t q = {};
  tag_value_t a, b;
  memset(&a, 0, sizeof(a));
  memset(&b, 0, sizeof(b));
  a.u16v = 1;
  b.u16v = 0;
  modbus_write_values_sent(&q, 7u, TAG_UINT16, &a);
  modbus_write_values_sent(&q, 7u, TAG_UINT16, &b);
  modbus_write_value_t r1 = modbus_write_values_result(&q, 7u);
  modbus_write_value_t r2 = modbus_write_values_result(&q, 7u);
  TEST_ASSERT_TRUE(r1.known);
  TEST_ASSERT_EQUAL_UINT16(1u, r1.v.u16);
  TEST_ASSERT_TRUE(r2.known);
  TEST_ASSERT_EQUAL_UINT16(0u, r2.v.u16);
  TEST_ASSERT_FALSE(modbus_write_values_result(&q, 7u).known);  // nothing left
}

void test_values_other_tag_unknown_but_consumed(void) {
  modbus_write_values_t q = {};
  tag_value_t a;
  memset(&a, 0, sizeof(a));
  a.bv = true;
  modbus_write_values_sent(&q, 1u, TAG_BOOL, &a);
  modbus_write_values_sent(&q, 2u, TAG_BOOL, &a);
  TEST_ASSERT_FALSE(modbus_write_values_result(&q, 2u).known);  // oldest is tag 1's
  modbus_write_value_t r = modbus_write_values_result(&q, 2u);
  TEST_ASSERT_TRUE(r.known);
  TEST_ASSERT_TRUE(r.v.b);
}

void test_values_unsent_takes_back_newest(void) {
  modbus_write_values_t q = {};
  tag_value_t a, b;
  memset(&a, 0, sizeof(a));
  memset(&b, 0, sizeof(b));
  a.i32v = -5;
  b.i32v = 9;
  modbus_write_values_sent(&q, 1u, TAG_INT32, &a);
  modbus_write_values_sent(&q, 2u, TAG_INT32, &b);
  modbus_write_values_unsent(&q);  // tag 2's write was not queued
  modbus_write_value_t r = modbus_write_values_result(&q, 1u);
  TEST_ASSERT_TRUE(r.known);
  TEST_ASSERT_EQUAL_INT32(-5, r.v.i32);
  TEST_ASSERT_FALSE(modbus_write_values_result(&q, 2u).known);
  modbus_write_values_unsent(&q);  // nothing: no-op
  TEST_ASSERT_EQUAL_UINT8(0u, q.count);
}

void test_values_overflow_keeps_order(void) {
  modbus_write_values_t q = {};
  tag_value_t v;
  memset(&v, 0, sizeof(v));
  for (uint32_t i = 0; i < MODBUS_WRITE_VALUES_DEPTH + 2u; i++) {
    v.u32v = i;
    modbus_write_values_sent(&q, 1u, TAG_UINT32, &v);
  }
  // One reply frees a ring entry; a write queued now must still come after
  // the two counted ones, so it is counted too.
  TEST_ASSERT_EQUAL_UINT32(0u, modbus_write_values_result(&q, 1u).v.u32);
  v.u32v = 777;
  modbus_write_values_sent(&q, 1u, TAG_UINT32, &v);
  for (uint32_t i = 1; i < MODBUS_WRITE_VALUES_DEPTH; i++) {
    modbus_write_value_t r = modbus_write_values_result(&q, 1u);
    TEST_ASSERT_TRUE(r.known);
    TEST_ASSERT_EQUAL_UINT32(i, r.v.u32);
  }
  for (uint32_t i = 0; i < 3u; i++) TEST_ASSERT_FALSE(modbus_write_values_result(&q, 1u).known);
  TEST_ASSERT_EQUAL_UINT32(0u, q.overflow);
  // Drained: values are recorded again.
  v.u32v = 5;
  modbus_write_values_sent(&q, 1u, TAG_UINT32, &v);
  TEST_ASSERT_TRUE(modbus_write_values_result(&q, 1u).known);
}

void test_values_unsent_in_overflow(void) {
  modbus_write_values_t q = {};
  tag_value_t v;
  memset(&v, 0, sizeof(v));
  for (uint32_t i = 0; i < MODBUS_WRITE_VALUES_DEPTH + 1u; i++) modbus_write_values_sent(&q, 1u, TAG_UINT16, &v);
  modbus_write_values_unsent(&q);
  TEST_ASSERT_EQUAL_UINT32(0u, q.overflow);
  TEST_ASSERT_EQUAL_UINT8(MODBUS_WRITE_VALUES_DEPTH, q.count);
}

void test_values_unsupported_type_unknown(void) {
  modbus_write_values_t q = {};
  tag_value_t v;
  memset(&v, 0, sizeof(v));
  modbus_write_values_sent(&q, 1u, TAG_STRING, &v);
  modbus_write_values_sent(&q, 1u, TAG_UINT16, NULL);
  TEST_ASSERT_FALSE(modbus_write_values_result(&q, 1u).known);
  TEST_ASSERT_FALSE(modbus_write_values_result(&q, 1u).known);
  TEST_ASSERT_FALSE(modbus_write_values_result(NULL, 1u).known);
}

/* ------------------------------------------------------------ text */

void test_value_text_per_type(void) {
  char buf[MODBUS_WRITE_VALUE_TEXT_MAX];
  modbus_write_value_t v;
  memset(&v, 0, sizeof(v));
  v.known = true;
  v.type = TAG_BOOL; v.v.b = true;
  TEST_ASSERT_EQUAL_STRING("1", modbus_write_value_text(&v, buf, sizeof(buf)));
  v.v.b = false;
  TEST_ASSERT_EQUAL_STRING("0", modbus_write_value_text(&v, buf, sizeof(buf)));
  v.type = TAG_UINT16; v.v.u16 = 65535;
  TEST_ASSERT_EQUAL_STRING("65535", modbus_write_value_text(&v, buf, sizeof(buf)));
  v.type = TAG_INT16; v.v.i16 = -32768;
  TEST_ASSERT_EQUAL_STRING("-32768", modbus_write_value_text(&v, buf, sizeof(buf)));
  v.type = TAG_UINT32; v.v.u32 = 4294967295u;
  TEST_ASSERT_EQUAL_STRING("4294967295", modbus_write_value_text(&v, buf, sizeof(buf)));
  v.type = TAG_INT32; v.v.i32 = INT32_MIN;
  TEST_ASSERT_EQUAL_STRING("-2147483648", modbus_write_value_text(&v, buf, sizeof(buf)));
  v.type = TAG_FLOAT32; v.v.f32 = 21.5f;
  TEST_ASSERT_EQUAL_STRING("21.5", modbus_write_value_text(&v, buf, sizeof(buf)));
  v.v.f32 = -3.4028235e38f;  // longest form fits (exponent digits differ by C library)
  TEST_ASSERT_EQUAL_STRING_LEN("-3.40282e+", modbus_write_value_text(&v, buf, sizeof(buf)), 10);
  v.known = false;
  TEST_ASSERT_EQUAL_STRING("?", modbus_write_value_text(&v, buf, sizeof(buf)));
  TEST_ASSERT_EQUAL_STRING("?", modbus_write_value_text(NULL, buf, sizeof(buf)));
}

void test_value_text_truncates_safely(void) {
  char buf[4];
  modbus_write_value_t v;
  memset(&v, 0, sizeof(v));
  v.known = true;
  v.type = TAG_UINT32;
  v.v.u32 = 123456;
  TEST_ASSERT_EQUAL_STRING("123", modbus_write_value_text(&v, buf, sizeof(buf)));
}

void test_not_logged_text(void) {
  char buf[MODBUS_WRITE_NOT_LOGGED_TEXT_MAX];
  TEST_ASSERT_EQUAL_STRING("", modbus_write_not_logged_text(0, 0, false, buf, sizeof(buf)));
  TEST_ASSERT_EQUAL_STRING(
      " (not logged since the last line for this tag: 1 failed, 2 confirmed, the last one failed)",
      modbus_write_not_logged_text(1, 2, true, buf, sizeof(buf)));
  TEST_ASSERT_EQUAL_STRING(
      " (not logged since the last line for this tag: 0 failed, 3 confirmed, the last one confirmed)",
      modbus_write_not_logged_text(0, 3, false, buf, sizeof(buf)));
  // Largest counts fit the documented buffer.
  modbus_write_not_logged_text(UINT32_MAX, UINT32_MAX, true, buf, sizeof(buf));
  TEST_ASSERT_TRUE(strlen(buf) < sizeof(buf) - 1u);
  TEST_ASSERT_NOT_NULL(strstr(buf, "the last one failed)"));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_operator_rate_never_suppressed);
  RUN_TEST(test_burst_then_suppressed_then_new_window);
  RUN_TEST(test_burst_is_per_tag);
  RUN_TEST(test_suppressed_last_failure_is_flushed);
  RUN_TEST(test_fail_confirm_fail_suppressed_next_line_says_so);
  RUN_TEST(test_fail_then_confirm_suppressed_last_is_confirmed);
  RUN_TEST(test_only_confirmations_hidden_not_flushed);
  RUN_TEST(test_flush_line_starts_new_window);
  RUN_TEST(test_flush_round_robin_over_tags);
  RUN_TEST(test_slot_with_hidden_failure_never_evicted);
  RUN_TEST(test_slot_without_hidden_failure_reused);
  RUN_TEST(test_millis_wrap);
  RUN_TEST(test_null_state_logs);
  RUN_TEST(test_values_in_reply_order);
  RUN_TEST(test_values_other_tag_unknown_but_consumed);
  RUN_TEST(test_values_unsent_takes_back_newest);
  RUN_TEST(test_values_overflow_keeps_order);
  RUN_TEST(test_values_unsent_in_overflow);
  RUN_TEST(test_values_unsupported_type_unknown);
  RUN_TEST(test_value_text_per_type);
  RUN_TEST(test_value_text_truncates_safely);
  RUN_TEST(test_not_logged_text);
  return UNITY_END();
}
