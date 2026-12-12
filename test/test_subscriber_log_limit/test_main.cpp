// Host-side unit tests for the subscriber WARN line limit (ISS-013 review).
// Run with:  pio test -e native -f test_subscriber_log_limit

#include <string.h>
#include <unity.h>

#include "subscriber_log_limit.h"

static subscriber_log_slot_t gSlot;
static subscriber_log_limit_t gLim;

void setUp(void) {
  memset(&gSlot, 0, sizeof(gSlot));
  memset(&gLim, 0, sizeof(gLim));
}
void tearDown(void) {}

/* ---- single slot ---- */

void test_slot_burst_logged_then_counted(void) {
  uint32_t before = 99;
  for (unsigned i = 0; i < SUBSCRIBER_LOG_BURST; i++) {
    TEST_ASSERT_TRUE(subscriber_log_slot_hit(&gSlot, 1000 + i * 100, &before));
    TEST_ASSERT_EQUAL_UINT32(0, before);
  }
  TEST_ASSERT_FALSE(subscriber_log_slot_hit(&gSlot, 1500, &before));
  TEST_ASSERT_FALSE(subscriber_log_slot_hit(&gSlot, 1600, &before));
  TEST_ASSERT_EQUAL_UINT32(2, gSlot.notLogged);
}

void test_slot_next_line_carries_count(void) {
  uint32_t before = 0;
  for (unsigned i = 0; i < SUBSCRIBER_LOG_BURST + 4; i++) subscriber_log_slot_hit(&gSlot, 0, NULL);
  TEST_ASSERT_TRUE(subscriber_log_slot_hit(&gSlot, SUBSCRIBER_LOG_WINDOW_MS, &before));
  TEST_ASSERT_EQUAL_UINT32(4, before);
  TEST_ASSERT_EQUAL_UINT32(0, gSlot.notLogged);
}

void test_slot_10hz_flood_is_bounded(void) {
  unsigned logged = 0;
  for (uint32_t t = 0; t < 60000; t += 100) {
    if (subscriber_log_slot_hit(&gSlot, t, NULL)) logged++;
  }
  // 6 windows of 10 s, 3 lines each.
  TEST_ASSERT_EQUAL_UINT(6 * SUBSCRIBER_LOG_BURST, logged);
}

void test_slot_operator_rate_always_logged(void) {
  // One mistake every few seconds never reaches the burst.
  for (uint32_t t = 0; t < 600000; t += 4000) {
    TEST_ASSERT_TRUE(subscriber_log_slot_hit(&gSlot, t, NULL));
  }
}

void test_slot_flush_only_after_window(void) {
  uint32_t n = 0;
  for (unsigned i = 0; i < SUBSCRIBER_LOG_BURST + 2; i++) subscriber_log_slot_hit(&gSlot, 100, NULL);
  TEST_ASSERT_FALSE(subscriber_log_slot_take_flush(&gSlot, 100 + SUBSCRIBER_LOG_WINDOW_MS - 1, &n));
  TEST_ASSERT_TRUE(subscriber_log_slot_take_flush(&gSlot, 100 + SUBSCRIBER_LOG_WINDOW_MS, &n));
  TEST_ASSERT_EQUAL_UINT32(2, n);
  TEST_ASSERT_FALSE(subscriber_log_slot_take_flush(&gSlot, 100 + 3 * SUBSCRIBER_LOG_WINDOW_MS, &n));
}

void test_slot_flush_nothing_pending(void) {
  uint32_t n = 0;
  subscriber_log_slot_hit(&gSlot, 0, NULL);
  TEST_ASSERT_FALSE(subscriber_log_slot_take_flush(&gSlot, 5 * SUBSCRIBER_LOG_WINDOW_MS, &n));
}

void test_slot_flush_opens_window(void) {
  uint32_t n = 0;
  for (unsigned i = 0; i < SUBSCRIBER_LOG_BURST + 1; i++) subscriber_log_slot_hit(&gSlot, 0, NULL);
  uint32_t t = SUBSCRIBER_LOG_WINDOW_MS;
  TEST_ASSERT_TRUE(subscriber_log_slot_take_flush(&gSlot, t, &n));
  // The summary was line 1 of the new window: BURST-1 more lines fit.
  for (unsigned i = 1; i < SUBSCRIBER_LOG_BURST; i++) TEST_ASSERT_TRUE(subscriber_log_slot_hit(&gSlot, t, NULL));
  TEST_ASSERT_FALSE(subscriber_log_slot_hit(&gSlot, t, NULL));
}

void test_slot_time_wrap(void) {
  uint32_t t0 = 0xFFFFF000u;
  for (unsigned i = 0; i < SUBSCRIBER_LOG_BURST; i++) subscriber_log_slot_hit(&gSlot, t0, NULL);
  TEST_ASSERT_FALSE(subscriber_log_slot_hit(&gSlot, t0 + 1000u, NULL));
  TEST_ASSERT_TRUE(subscriber_log_slot_hit(&gSlot, t0 + SUBSCRIBER_LOG_WINDOW_MS, NULL));
}

void test_slot_null_logs(void) {
  uint32_t before = 5;
  TEST_ASSERT_TRUE(subscriber_log_slot_hit(NULL, 0, &before));
  TEST_ASSERT_EQUAL_UINT32(0, before);
  TEST_ASSERT_FALSE(subscriber_log_slot_take_flush(NULL, 0, &before));
}

void test_slot_count_saturates(void) {
  gSlot.lines = SUBSCRIBER_LOG_BURST;
  gSlot.windowStartMs = 0;
  gSlot.notLogged = UINT32_MAX;
  TEST_ASSERT_FALSE(subscriber_log_slot_hit(&gSlot, 1, NULL));
  TEST_ASSERT_EQUAL_UINT32(UINT32_MAX, gSlot.notLogged);
}

/* ---- per-tag limiter ---- */

void test_limit_tags_are_independent(void) {
  for (unsigned i = 0; i < SUBSCRIBER_LOG_BURST; i++) {
    TEST_ASSERT_TRUE(subscriber_log_limit_hit(&gLim, 1, SUBSCRIBER_CMD_OUT_OF_RANGE, 0, NULL));
  }
  TEST_ASSERT_FALSE(subscriber_log_limit_hit(&gLim, 1, SUBSCRIBER_CMD_OUT_OF_RANGE, 0, NULL));
  TEST_ASSERT_TRUE(subscriber_log_limit_hit(&gLim, 2, SUBSCRIBER_CMD_OUT_OF_RANGE, 0, NULL));
}

void test_limit_flush_reports_key_count_and_last_reason(void) {
  for (unsigned i = 0; i < SUBSCRIBER_LOG_BURST; i++) {
    subscriber_log_limit_hit(&gLim, 7, SUBSCRIBER_CMD_OUT_OF_RANGE, 0, NULL);
  }
  subscriber_log_limit_hit(&gLim, 7, SUBSCRIBER_CMD_OUT_OF_RANGE, 1, NULL);
  subscriber_log_limit_hit(&gLim, 7, SUBSCRIBER_CMD_WRONG_TYPE, 2, NULL);
  uint32_t key = 0, n = 0;
  subscriber_cmd_result_t last = SUBSCRIBER_CMD_OK;
  TEST_ASSERT_FALSE(subscriber_log_limit_take_flush(&gLim, 5000, &key, &n, &last));
  TEST_ASSERT_TRUE(subscriber_log_limit_take_flush(&gLim, SUBSCRIBER_LOG_WINDOW_MS, &key, &n, &last));
  TEST_ASSERT_EQUAL_UINT32(7, key);
  TEST_ASSERT_EQUAL_UINT32(2, n);
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_WRONG_TYPE, last);
  TEST_ASSERT_FALSE(subscriber_log_limit_take_flush(&gLim, SUBSCRIBER_LOG_WINDOW_MS, &key, &n, &last));
}

void test_limit_flush_round_robin(void) {
  for (uint32_t k = 1; k <= 2; k++) {
    for (unsigned i = 0; i < SUBSCRIBER_LOG_BURST + 1; i++) {
      subscriber_log_limit_hit(&gLim, k, SUBSCRIBER_CMD_OUT_OF_RANGE, 0, NULL);
    }
  }
  uint32_t a = 0, b = 0;
  TEST_ASSERT_TRUE(subscriber_log_limit_take_flush(&gLim, SUBSCRIBER_LOG_WINDOW_MS, &a, NULL, NULL));
  TEST_ASSERT_TRUE(subscriber_log_limit_take_flush(&gLim, SUBSCRIBER_LOG_WINDOW_MS, &b, NULL, NULL));
  TEST_ASSERT_TRUE(a != b);
}

void test_limit_full_table_logs_without_limit(void) {
  // Fill every slot with a pending count.
  for (uint32_t k = 0; k < SUBSCRIBER_LOG_SLOTS; k++) {
    for (unsigned i = 0; i < SUBSCRIBER_LOG_BURST + 1; i++) {
      subscriber_log_limit_hit(&gLim, k, SUBSCRIBER_CMD_OUT_OF_RANGE, 0, NULL);
    }
  }
  for (unsigned i = 0; i < 10; i++) {
    TEST_ASSERT_TRUE(subscriber_log_limit_hit(&gLim, 1000, SUBSCRIBER_CMD_OUT_OF_RANGE, 0, NULL));
  }
}

void test_limit_idle_slot_reused(void) {
  for (uint32_t k = 0; k < SUBSCRIBER_LOG_SLOTS; k++) {
    subscriber_log_limit_hit(&gLim, k, SUBSCRIBER_CMD_OUT_OF_RANGE, 0, NULL);
  }
  // After the windows ended, a new key gets an idle slot and is limited again.
  uint32_t t = SUBSCRIBER_LOG_WINDOW_MS;
  for (unsigned i = 0; i < SUBSCRIBER_LOG_BURST; i++) {
    TEST_ASSERT_TRUE(subscriber_log_limit_hit(&gLim, 1000, SUBSCRIBER_CMD_OUT_OF_RANGE, t, NULL));
  }
  TEST_ASSERT_FALSE(subscriber_log_limit_hit(&gLim, 1000, SUBSCRIBER_CMD_OUT_OF_RANGE, t, NULL));
}

void test_limit_slot_with_pending_count_not_taken(void) {
  for (uint32_t k = 0; k < SUBSCRIBER_LOG_SLOTS; k++) {
    for (unsigned i = 0; i < SUBSCRIBER_LOG_BURST + 1; i++) {
      subscriber_log_limit_hit(&gLim, k, SUBSCRIBER_CMD_OUT_OF_RANGE, 0, NULL);
    }
  }
  // Windows ended but counts are pending: a new key must not evict them.
  subscriber_log_limit_hit(&gLim, 1000, SUBSCRIBER_CMD_OUT_OF_RANGE, 2 * SUBSCRIBER_LOG_WINDOW_MS, NULL);
  unsigned flushed = 0;
  uint32_t n = 0;
  while (subscriber_log_limit_take_flush(&gLim, 2 * SUBSCRIBER_LOG_WINDOW_MS, NULL, &n, NULL)) {
    TEST_ASSERT_EQUAL_UINT32(1, n);
    flushed++;
  }
  TEST_ASSERT_EQUAL_UINT(SUBSCRIBER_LOG_SLOTS, flushed);
}

void test_limit_unknown_topic_key(void) {
  TEST_ASSERT_TRUE(subscriber_log_limit_hit(&gLim, SUBSCRIBER_LOG_KEY_UNKNOWN_TOPIC,
                                            SUBSCRIBER_CMD_OK, 0, NULL));
}

void test_limit_null(void) {
  uint32_t before = 3;
  TEST_ASSERT_TRUE(subscriber_log_limit_hit(NULL, 1, SUBSCRIBER_CMD_OUT_OF_RANGE, 0, &before));
  TEST_ASSERT_EQUAL_UINT32(0, before);
  TEST_ASSERT_FALSE(subscriber_log_limit_take_flush(NULL, 0, NULL, NULL, NULL));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_slot_burst_logged_then_counted);
  RUN_TEST(test_slot_next_line_carries_count);
  RUN_TEST(test_slot_10hz_flood_is_bounded);
  RUN_TEST(test_slot_operator_rate_always_logged);
  RUN_TEST(test_slot_flush_only_after_window);
  RUN_TEST(test_slot_flush_nothing_pending);
  RUN_TEST(test_slot_flush_opens_window);
  RUN_TEST(test_slot_time_wrap);
  RUN_TEST(test_slot_null_logs);
  RUN_TEST(test_slot_count_saturates);
  RUN_TEST(test_limit_tags_are_independent);
  RUN_TEST(test_limit_flush_reports_key_count_and_last_reason);
  RUN_TEST(test_limit_flush_round_robin);
  RUN_TEST(test_limit_full_table_logs_without_limit);
  RUN_TEST(test_limit_idle_slot_reused);
  RUN_TEST(test_limit_slot_with_pending_count_not_taken);
  RUN_TEST(test_limit_unknown_topic_key);
  RUN_TEST(test_limit_null);
  return UNITY_END();
}
