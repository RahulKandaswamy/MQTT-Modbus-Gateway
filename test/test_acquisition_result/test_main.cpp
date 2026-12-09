// Host-side tests for what a failed read does to a tag's value (acquisition_result,
// ISS-048): a temporary failure keeps the last good value valid, a final one
// invalidates it at once; a read the dispatcher could not take keeps the value
// only when its queue was full. The age limit (acquisition_age, ADR 0014)
// stays the upper bound of a held value.
// Run with:  pio test -e native -f test_acquisition_result

#include <stdint.h>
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

/* ------------------------------------------------- response decision */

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

/* ------------------------------------------------- post refused */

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

/* ------------------------------------------------- tag model
 * Mirrors the response handler of acquisition_task (acquisition.cpp): the
 * runtime fields it writes, the oldest-value tracker it feeds, and the stale
 * check of acquisition_expire_stale(). Scan 1 s, max age 10 s (the floor). */

static const uint32_t kMaxAge = 10000u;

typedef struct {
  float value;
  uint32_t timestamp;
  bool valid;
  bool changed;
} model_tag_t;

typedef struct {
  model_tag_t tag;
  acquisition_expiry_t expiry;
} model_t;

static void model_reset(model_t* m) {
  m->tag.value = 0.0f;
  m->tag.timestamp = 0u;
  m->tag.valid = false;
  m->tag.changed = false;
  acquisition_expiry_clear(&m->expiry);
}

static void model_reply(model_t* m, sys_status_t status, bool temporary, float value,
                        uint32_t nowMs) {
  if (status == SYS_OK) {
    m->tag.value = value;
    m->tag.valid = true;
    m->tag.timestamp = nowMs;
    m->tag.changed = true;
    acquisition_expiry_note(&m->expiry, nowMs, nowMs);
  } else if (acquisition_read_fail_invalidates(status, temporary)) {
    m->tag.valid = false;
  }
  // else: temporary failure, nothing written, the age is not refreshed
}

static void model_ok(model_t* m, float value, uint32_t nowMs) {
  model_reply(m, SYS_OK, false, value, nowMs);
}
static void model_temporary(model_t* m, uint32_t nowMs) {
  model_reply(m, SYS_ERR_FAIL, true, 0.0f, nowMs);
}
static void model_final(model_t* m, uint32_t nowMs) {
  model_reply(m, SYS_ERR_FAIL, false, 0.0f, nowMs);
}

/* The stale check of one loop pass (only when the tracker says it is due). */
static void model_stale_pass(model_t* m, uint32_t nowMs) {
  if (!acquisition_expiry_due(&m->expiry, nowMs, kMaxAge)) return;
  acquisition_expiry_clear(&m->expiry);
  if (!m->tag.valid) return;
  if (acquisition_value_stale(nowMs, m->tag.timestamp, kMaxAge)) {
    m->tag.valid = false;
  } else {
    acquisition_expiry_note(&m->expiry, m->tag.timestamp, nowMs);
  }
}

/* The publisher sends changed values and clears the flag. */
static void model_publish(model_t* m) { m->tag.changed = false; }

void test_alternating_ok_and_temporary_keeps_last_value_valid(void) {
  // A slave that answers every other read (ISS-048): the tag never flips.
  model_t m;
  model_reset(&m);
  uint32_t lastGood = 0u;
  float lastValue = 0.0f;
  for (uint32_t scan = 0; scan < 40u; scan++) {
    const uint32_t now = 1000u + scan * 1000u;
    if ((scan % 2u) == 0u) {
      lastValue = 10.0f + (float)scan;
      lastGood = now;
      model_ok(&m, lastValue, now);
      TEST_ASSERT_TRUE(m.tag.changed);
      model_publish(&m);
    } else {
      model_temporary(&m, now);
      TEST_ASSERT_TRUE(m.tag.valid);
      TEST_ASSERT_EQUAL_FLOAT(lastValue, m.tag.value);
      // The age stays measured from the last good reply.
      TEST_ASSERT_EQUAL_UINT32(lastGood, m.tag.timestamp);
      // No new value: nothing to publish as changed.
      TEST_ASSERT_FALSE(m.tag.changed);
    }
    model_stale_pass(&m, now + 500u);
    TEST_ASSERT_TRUE(m.tag.valid);
  }
}

void test_temporary_keeps_changed_flag_of_unpublished_value(void) {
  // A good value not yet published stays marked changed through a timeout.
  model_t m;
  model_reset(&m);
  model_ok(&m, 5.0f, 1000u);
  model_temporary(&m, 2000u);
  TEST_ASSERT_TRUE(m.tag.valid);
  TEST_ASSERT_TRUE(m.tag.changed);
  TEST_ASSERT_EQUAL_FLOAT(5.0f, m.tag.value);
}

void test_temporary_failures_do_not_refresh_age_so_max_age_expires(void) {
  model_t m;
  model_reset(&m);
  model_ok(&m, 7.0f, 1000u);
  // Only temporary failures from now on (every scan).
  for (uint32_t now = 2000u; now <= 1000u + kMaxAge; now += 1000u) {
    model_temporary(&m, now);
    model_stale_pass(&m, now);
    TEST_ASSERT_TRUE(m.tag.valid);  // exactly kMaxAge old is not stale
    TEST_ASSERT_EQUAL_UINT32(1000u, m.tag.timestamp);
  }
  // One millisecond past the max age of the last good reply: invalid.
  model_temporary(&m, 1000u + kMaxAge + 1u);
  TEST_ASSERT_TRUE(acquisition_expiry_due(&m.expiry, 1000u + kMaxAge + 1u, kMaxAge));
  model_stale_pass(&m, 1000u + kMaxAge + 1u);
  TEST_ASSERT_FALSE(m.tag.valid);
  // A later temporary failure does not bring it back.
  model_temporary(&m, 1000u + kMaxAge + 1000u);
  TEST_ASSERT_FALSE(m.tag.valid);
}

void test_held_value_expires_across_millis_wrap(void) {
  model_t m;
  model_reset(&m);
  const uint32_t t0 = 0xFFFFF000u;  // 4096 ms before the wrap
  model_ok(&m, 1.0f, t0);
  model_temporary(&m, t0 + 5000u);   // wrapped
  model_stale_pass(&m, t0 + 5000u);
  TEST_ASSERT_TRUE(m.tag.valid);
  model_temporary(&m, t0 + kMaxAge + 1u);
  model_stale_pass(&m, t0 + kMaxAge + 1u);
  TEST_ASSERT_FALSE(m.tag.valid);
}

void test_final_failure_invalidates_at_once(void) {
  model_t m;
  model_reset(&m);
  model_ok(&m, 3.0f, 1000u);
  model_final(&m, 2000u);
  TEST_ASSERT_FALSE(m.tag.valid);
  // Value and timestamp of the last good read stay (not published while invalid).
  TEST_ASSERT_EQUAL_FLOAT(3.0f, m.tag.value);
  TEST_ASSERT_EQUAL_UINT32(1000u, m.tag.timestamp);
  // The next good reply makes it valid again.
  model_ok(&m, 4.0f, 3000u);
  TEST_ASSERT_TRUE(m.tag.valid);
  TEST_ASSERT_EQUAL_FLOAT(4.0f, m.tag.value);
}

void test_final_after_temporary_invalidates(void) {
  model_t m;
  model_reset(&m);
  model_ok(&m, 3.0f, 1000u);
  model_temporary(&m, 2000u);
  TEST_ASSERT_TRUE(m.tag.valid);
  model_final(&m, 3000u);
  TEST_ASSERT_FALSE(m.tag.valid);
}

void test_temporary_does_not_revive_an_invalid_tag(void) {
  model_t m;
  model_reset(&m);
  model_temporary(&m, 1000u);  // never read good
  TEST_ASSERT_FALSE(m.tag.valid);
  model_ok(&m, 2.0f, 2000u);
  model_final(&m, 3000u);
  model_temporary(&m, 4000u);  // invalid stays invalid
  TEST_ASSERT_FALSE(m.tag.valid);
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
  RUN_TEST(test_alternating_ok_and_temporary_keeps_last_value_valid);
  RUN_TEST(test_temporary_keeps_changed_flag_of_unpublished_value);
  RUN_TEST(test_temporary_failures_do_not_refresh_age_so_max_age_expires);
  RUN_TEST(test_held_value_expires_across_millis_wrap);
  RUN_TEST(test_final_failure_invalidates_at_once);
  RUN_TEST(test_final_after_temporary_invalidates);
  RUN_TEST(test_temporary_does_not_revive_an_invalid_tag);
  return UNITY_END();
}
