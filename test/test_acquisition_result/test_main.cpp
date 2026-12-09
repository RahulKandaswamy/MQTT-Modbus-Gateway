// Host-side tests for what a read result does to a tag's value (acquisition_result,
// ISS-048): a temporary failure keeps the last good value valid, a final one
// invalidates it at once; a read the dispatcher could not take keeps the value
// only when its queue was full. The age limit (acquisition_age, ADR 0014)
// stays the upper bound of a held value. Every scenario drives the functions
// the acquisition task calls (acquisition_apply_response, _apply_not_sent,
// acquisition_expire_tag), on a real tag_runtime_t.
// Run with:  pio test -e native -f test_acquisition_result

#include <stdint.h>
#include <string.h>
#include <unity.h>

#include "acquisition_age.h"
#include "acquisition_result.h"

void setUp(void) {}
void tearDown(void) {}

static const sys_status_t kFailStatuses[] = {
    SYS_ERR_FAIL,      SYS_ERR_INVALID_PARAM, SYS_ERR_INVALID_STATE, SYS_ERR_NOT_FOUND,
    SYS_ERR_NO_MEMORY, SYS_ERR_TIMEOUT,       SYS_ERR_BUSY,
};
static const unsigned kFailStatusCount = sizeof(kFailStatuses) / sizeof(kFailStatuses[0]);

/* ------------------------------------------------- decisions */

void test_read_ok_never_invalidates(void) {
  // SYS_OK is not a failure; the fail kind is ignored then.
  TEST_ASSERT_FALSE(acquisition_read_fail_invalidates(SYS_OK, false));
  TEST_ASSERT_FALSE(acquisition_read_fail_invalidates(SYS_OK, true));
}

void test_read_final_failure_invalidates_for_every_status(void) {
  for (unsigned i = 0; i < kFailStatusCount; i++) {
    TEST_ASSERT_TRUE_MESSAGE(acquisition_read_fail_invalidates(kFailStatuses[i], false),
                             "a final failure must invalidate the tag");
  }
}

void test_read_temporary_failure_keeps_for_every_status(void) {
  for (unsigned i = 0; i < kFailStatusCount; i++) {
    TEST_ASSERT_FALSE_MESSAGE(acquisition_read_fail_invalidates(kFailStatuses[i], true),
                              "a temporary failure must keep the tag's value");
  }
}

void test_not_sent_busy_keeps(void) {
  // Dispatcher queue full after its wait: a local, temporary problem.
  TEST_ASSERT_FALSE(acquisition_not_sent_invalidates(SYS_ERR_BUSY));
}

void test_not_sent_dispatcher_not_running_invalidates(void) {
  TEST_ASSERT_TRUE(acquisition_not_sent_invalidates(SYS_ERR_INVALID_STATE));
}

void test_not_sent_invalid_param_invalidates(void) {
  TEST_ASSERT_TRUE(acquisition_not_sent_invalidates(SYS_ERR_INVALID_PARAM));
}

void test_not_sent_other_statuses_invalidate(void) {
  // Not returned by protocol_dispatcher_post() today: final by default.
  TEST_ASSERT_TRUE(acquisition_not_sent_invalidates(SYS_ERR_FAIL));
  TEST_ASSERT_TRUE(acquisition_not_sent_invalidates(SYS_ERR_NOT_FOUND));
  TEST_ASSERT_TRUE(acquisition_not_sent_invalidates(SYS_ERR_NO_MEMORY));
  TEST_ASSERT_TRUE(acquisition_not_sent_invalidates(SYS_ERR_TIMEOUT));
}

void test_not_sent_ok_is_not_a_failure(void) {
  TEST_ASSERT_FALSE(acquisition_not_sent_invalidates(SYS_OK));
}

/* ------------------------------------------------- one tag, real functions
 * Scan 1 s, max age 10 s (the floor). */

static const uint32_t kMaxAge = 10000u;

static tag_runtime_t rt;
static acquisition_expiry_t expiry;

static void reset_tag(void) {
  memset(&rt, 0, sizeof(rt));
  acquisition_expiry_clear(&expiry);
}

static tag_value_t f32(float v) {
  tag_value_t value;
  memset(&value, 0, sizeof(value));
  value.f32v = v;
  return value;
}

/* A response through the task's path: apply, then the age tracker on STORED. */
static acquisition_apply_t reply(sys_status_t status, bool temporary, float v, uint32_t nowMs) {
  const tag_value_t value = f32(v);
  const acquisition_apply_t a = acquisition_apply_response(&rt, status, temporary, &value, nowMs);
  if (a == ACQ_APPLY_STORED) acquisition_expiry_note(&expiry, nowMs, nowMs);
  return a;
}
static acquisition_apply_t ok(float v, uint32_t nowMs) { return reply(SYS_OK, false, v, nowMs); }
static acquisition_apply_t temporary(uint32_t nowMs) { return reply(SYS_ERR_FAIL, true, 0.0f, nowMs); }
static acquisition_apply_t final_fail(uint32_t nowMs) { return reply(SYS_ERR_FAIL, false, 0.0f, nowMs); }

/* The stale check of one loop pass: only when the tracker says it is due. */
static void stale_pass(uint32_t nowMs) {
  if (!acquisition_expiry_due(&expiry, nowMs, kMaxAge)) return;
  acquisition_expiry_clear(&expiry);
  (void)acquisition_expire_tag(&rt, &expiry, nowMs, kMaxAge);
}

void test_apply_ok_stores_value_valid_time_changed(void) {
  reset_tag();
  TEST_ASSERT_EQUAL(ACQ_APPLY_STORED, ok(12.5f, 4321u));
  TEST_ASSERT_TRUE(rt.valid);
  TEST_ASSERT_TRUE(rt.changed);
  TEST_ASSERT_EQUAL_UINT32(4321u, rt.timestamp);
  TEST_ASSERT_EQUAL_FLOAT(12.5f, rt.value.f32v);
}

void test_alternating_ok_and_temporary_keeps_last_value_valid(void) {
  // A slave that answers every other read (ISS-048): the tag never flips.
  reset_tag();
  uint32_t lastGood = 0u;
  float lastValue = 0.0f;
  for (uint32_t scan = 0; scan < 40u; scan++) {
    const uint32_t now = 1000u + scan * 1000u;
    if ((scan % 2u) == 0u) {
      lastValue = 10.0f + (float)scan;
      lastGood = now;
      TEST_ASSERT_EQUAL(ACQ_APPLY_STORED, ok(lastValue, now));
      rt.changed = false;  // the publisher sent it
    } else {
      TEST_ASSERT_EQUAL(ACQ_APPLY_KEPT, temporary(now));
      TEST_ASSERT_TRUE(rt.valid);
      TEST_ASSERT_EQUAL_FLOAT(lastValue, rt.value.f32v);
      // The age stays measured from the last good reply.
      TEST_ASSERT_EQUAL_UINT32(lastGood, rt.timestamp);
      // No new value: nothing to publish as changed.
      TEST_ASSERT_FALSE(rt.changed);
    }
    stale_pass(now + 500u);
    TEST_ASSERT_TRUE(rt.valid);
  }
}

void test_temporary_keeps_changed_flag_of_unpublished_value(void) {
  // A good value not yet published stays marked changed through a timeout.
  reset_tag();
  ok(5.0f, 1000u);
  TEST_ASSERT_EQUAL(ACQ_APPLY_KEPT, temporary(2000u));
  TEST_ASSERT_TRUE(rt.valid);
  TEST_ASSERT_TRUE(rt.changed);
  TEST_ASSERT_EQUAL_FLOAT(5.0f, rt.value.f32v);
}

void test_temporary_failures_do_not_refresh_age_so_max_age_expires(void) {
  reset_tag();
  ok(7.0f, 1000u);
  // Only temporary failures from now on (every scan).
  for (uint32_t now = 2000u; now <= 1000u + kMaxAge; now += 1000u) {
    temporary(now);
    stale_pass(now);
    TEST_ASSERT_TRUE(rt.valid);  // exactly kMaxAge old is not stale
    TEST_ASSERT_EQUAL_UINT32(1000u, rt.timestamp);
  }
  // One millisecond past the max age of the last good reply: invalid.
  temporary(1000u + kMaxAge + 1u);
  TEST_ASSERT_TRUE(acquisition_expiry_due(&expiry, 1000u + kMaxAge + 1u, kMaxAge));
  stale_pass(1000u + kMaxAge + 1u);
  TEST_ASSERT_FALSE(rt.valid);
  TEST_ASSERT_EQUAL_UINT32(1000u, rt.timestamp);  // kept: the last good read
  // A later temporary failure does not bring it back.
  TEST_ASSERT_EQUAL(ACQ_APPLY_NONE, temporary(1000u + kMaxAge + 1000u));
  TEST_ASSERT_FALSE(rt.valid);
}

void test_held_value_expires_across_millis_wrap(void) {
  reset_tag();
  const uint32_t t0 = 0xFFFFF000u;  // 4096 ms before the wrap
  ok(1.0f, t0);
  temporary(t0 + 5000u);  // wrapped
  stale_pass(t0 + 5000u);
  TEST_ASSERT_TRUE(rt.valid);
  temporary(t0 + kMaxAge + 1u);
  stale_pass(t0 + kMaxAge + 1u);
  TEST_ASSERT_FALSE(rt.valid);
}

void test_final_failure_invalidates_at_once(void) {
  reset_tag();
  ok(3.0f, 1000u);
  TEST_ASSERT_EQUAL(ACQ_APPLY_INVALIDATED, final_fail(2000u));
  TEST_ASSERT_FALSE(rt.valid);
  // Value and timestamp of the last good read stay (not published while invalid).
  TEST_ASSERT_EQUAL_FLOAT(3.0f, rt.value.f32v);
  TEST_ASSERT_EQUAL_UINT32(1000u, rt.timestamp);
  // A second final failure changes nothing (logged once, on the change).
  TEST_ASSERT_EQUAL(ACQ_APPLY_NONE, final_fail(3000u));
  // The next good reply makes it valid again.
  TEST_ASSERT_EQUAL(ACQ_APPLY_STORED, ok(4.0f, 4000u));
  TEST_ASSERT_TRUE(rt.valid);
  TEST_ASSERT_EQUAL_FLOAT(4.0f, rt.value.f32v);
}

void test_final_failure_for_every_status_invalidates(void) {
  for (unsigned i = 0; i < kFailStatusCount; i++) {
    reset_tag();
    ok(1.0f, 1000u);
    TEST_ASSERT_EQUAL(ACQ_APPLY_INVALIDATED, reply(kFailStatuses[i], false, 0.0f, 2000u));
    TEST_ASSERT_FALSE(rt.valid);
  }
}

void test_final_after_temporary_invalidates(void) {
  reset_tag();
  ok(3.0f, 1000u);
  TEST_ASSERT_EQUAL(ACQ_APPLY_KEPT, temporary(2000u));
  TEST_ASSERT_EQUAL(ACQ_APPLY_INVALIDATED, final_fail(3000u));
  TEST_ASSERT_FALSE(rt.valid);
}

void test_temporary_does_not_revive_an_invalid_tag(void) {
  reset_tag();
  TEST_ASSERT_EQUAL(ACQ_APPLY_NONE, temporary(1000u));  // never read good
  TEST_ASSERT_FALSE(rt.valid);
  ok(2.0f, 2000u);
  final_fail(3000u);
  TEST_ASSERT_EQUAL(ACQ_APPLY_NONE, temporary(4000u));  // invalid stays invalid
  TEST_ASSERT_FALSE(rt.valid);
}

void test_temporary_failure_does_not_arm_the_age_tracker(void) {
  reset_tag();
  temporary(1000u);
  TEST_ASSERT_FALSE(expiry.armed);
}

void test_apply_response_null_arguments(void) {
  reset_tag();
  TEST_ASSERT_EQUAL(ACQ_APPLY_NONE,
                    acquisition_apply_response(NULL, SYS_OK, false, NULL, 1000u));
  TEST_ASSERT_EQUAL(ACQ_APPLY_NONE, acquisition_apply_response(&rt, SYS_OK, false, NULL, 1000u));
  TEST_ASSERT_FALSE(rt.valid);
}

/* ------------------------------------------------- read not sent */

void test_apply_not_sent_busy_keeps_valid_value(void) {
  reset_tag();
  ok(6.0f, 1000u);
  TEST_ASSERT_EQUAL(ACQ_APPLY_KEPT, acquisition_apply_not_sent(&rt, SYS_ERR_BUSY));
  TEST_ASSERT_TRUE(rt.valid);
  TEST_ASSERT_EQUAL_UINT32(1000u, rt.timestamp);
}

void test_apply_not_sent_busy_on_invalid_tag_is_none(void) {
  reset_tag();
  TEST_ASSERT_EQUAL(ACQ_APPLY_NONE, acquisition_apply_not_sent(&rt, SYS_ERR_BUSY));
  TEST_ASSERT_FALSE(rt.valid);
}

void test_apply_not_sent_dispatcher_stopped_invalidates(void) {
  reset_tag();
  ok(6.0f, 1000u);
  TEST_ASSERT_EQUAL(ACQ_APPLY_INVALIDATED, acquisition_apply_not_sent(&rt, SYS_ERR_INVALID_STATE));
  TEST_ASSERT_FALSE(rt.valid);
  TEST_ASSERT_EQUAL(ACQ_APPLY_NONE, acquisition_apply_not_sent(&rt, SYS_ERR_INVALID_STATE));
}

void test_apply_not_sent_invalid_param_invalidates(void) {
  reset_tag();
  ok(6.0f, 1000u);
  TEST_ASSERT_EQUAL(ACQ_APPLY_INVALIDATED, acquisition_apply_not_sent(&rt, SYS_ERR_INVALID_PARAM));
  TEST_ASSERT_FALSE(rt.valid);
}

void test_apply_not_sent_ok_and_null_change_nothing(void) {
  reset_tag();
  ok(6.0f, 1000u);
  TEST_ASSERT_EQUAL(ACQ_APPLY_NONE, acquisition_apply_not_sent(&rt, SYS_OK));
  TEST_ASSERT_TRUE(rt.valid);
  TEST_ASSERT_EQUAL(ACQ_APPLY_NONE, acquisition_apply_not_sent(NULL, SYS_ERR_INVALID_STATE));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_read_ok_never_invalidates);
  RUN_TEST(test_read_final_failure_invalidates_for_every_status);
  RUN_TEST(test_read_temporary_failure_keeps_for_every_status);
  RUN_TEST(test_not_sent_busy_keeps);
  RUN_TEST(test_not_sent_dispatcher_not_running_invalidates);
  RUN_TEST(test_not_sent_invalid_param_invalidates);
  RUN_TEST(test_not_sent_other_statuses_invalidate);
  RUN_TEST(test_not_sent_ok_is_not_a_failure);
  RUN_TEST(test_apply_ok_stores_value_valid_time_changed);
  RUN_TEST(test_alternating_ok_and_temporary_keeps_last_value_valid);
  RUN_TEST(test_temporary_keeps_changed_flag_of_unpublished_value);
  RUN_TEST(test_temporary_failures_do_not_refresh_age_so_max_age_expires);
  RUN_TEST(test_held_value_expires_across_millis_wrap);
  RUN_TEST(test_final_failure_invalidates_at_once);
  RUN_TEST(test_final_failure_for_every_status_invalidates);
  RUN_TEST(test_final_after_temporary_invalidates);
  RUN_TEST(test_temporary_does_not_revive_an_invalid_tag);
  RUN_TEST(test_temporary_failure_does_not_arm_the_age_tracker);
  RUN_TEST(test_apply_response_null_arguments);
  RUN_TEST(test_apply_not_sent_busy_keeps_valid_value);
  RUN_TEST(test_apply_not_sent_busy_on_invalid_tag_is_none);
  RUN_TEST(test_apply_not_sent_dispatcher_stopped_invalidates);
  RUN_TEST(test_apply_not_sent_invalid_param_invalidates);
  RUN_TEST(test_apply_not_sent_ok_and_null_change_nothing);
  return UNITY_END();
}
