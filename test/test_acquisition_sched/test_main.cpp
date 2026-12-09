// Host-side tests for the acquisition scan scheduling (acquisition_sched, ISS-010):
// one read in flight per tag, the per-slave poll decision, the DOWN sweep.
// Run with:  pio test -e native -f test_acquisition_sched

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <unity.h>

#include "acquisition_sched.h"

void setUp(void) {}
void tearDown(void) {}

/* Fake poll decision: returns `next` and counts the calls (the real one,
 * modbus_poll_decision, consumes a probe when it returns PROBE). */
typedef struct {
  modbus_poll_t next;
  unsigned calls;
} fake_decision_t;

static modbus_poll_t fake_decide(void* ctx) {
  fake_decision_t* f = (fake_decision_t*)ctx;
  f->calls++;
  return f->next;
}

static const uint32_t kTimeout = 10000u;

/* ---------------------------------------------------------- pending marks */

void test_pending_zero_initialised_is_idle(void) {
  acquisition_tag_sched_t s;
  memset(&s, 0, sizeof(s));
  TEST_ASSERT_FALSE(acquisition_pending_active(&s, 0u, kTimeout));
  TEST_ASSERT_FALSE(acquisition_pending_active(&s, 123456u, kTimeout));
}

void test_pending_set_then_active(void) {
  acquisition_tag_sched_t s = {};
  acquisition_pending_set(&s, 1000u);
  TEST_ASSERT_TRUE(acquisition_pending_active(&s, 1000u, kTimeout));
  TEST_ASSERT_TRUE(acquisition_pending_active(&s, 5000u, kTimeout));
}

void test_pending_clear_on_response(void) {
  acquisition_tag_sched_t s = {};
  acquisition_pending_set(&s, 1000u);
  acquisition_pending_clear(&s);
  TEST_ASSERT_FALSE(acquisition_pending_active(&s, 1001u, kTimeout));
}

void test_pending_clear_when_idle_stays_idle(void) {
  acquisition_tag_sched_t s = {};
  acquisition_pending_clear(&s);
  TEST_ASSERT_FALSE(acquisition_pending_active(&s, 0u, kTimeout));
}

void test_pending_exactly_timeout_old_still_pending(void) {
  acquisition_tag_sched_t s = {};
  acquisition_pending_set(&s, 1000u);
  TEST_ASSERT_TRUE(acquisition_pending_active(&s, 1000u + kTimeout, kTimeout));
  TEST_ASSERT_TRUE(s.pending);
}

void test_pending_one_ms_past_timeout_cleared(void) {
  acquisition_tag_sched_t s = {};
  acquisition_pending_set(&s, 1000u);
  TEST_ASSERT_FALSE(acquisition_pending_active(&s, 1000u + kTimeout + 1u, kTimeout));
  // The mark is gone, not just reported inactive once.
  TEST_ASSERT_FALSE(s.pending);
  TEST_ASSERT_FALSE(acquisition_pending_active(&s, 1000u, kTimeout));
}

void test_pending_across_millis_wrap(void) {
  acquisition_tag_sched_t s = {};
  const uint32_t since = 0xFFFFF000u;  // 4096 ms before the wrap
  acquisition_pending_set(&s, since);
  // 4096 + 5000 ms later, after the wrap: still within the timeout.
  TEST_ASSERT_TRUE(acquisition_pending_active(&s, 5000u, kTimeout));
  // Exactly the timeout after the wrap.
  TEST_ASSERT_TRUE(acquisition_pending_active(&s, since + kTimeout, kTimeout));
  // One more ms: cleared.
  TEST_ASSERT_FALSE(acquisition_pending_active(&s, since + kTimeout + 1u, kTimeout));
}

void test_pending_since_in_future_reads_as_old(void) {
  // A stamp after now (cannot happen in one task) is a huge age: cleared, so
  // the tag is read again rather than blocked.
  acquisition_tag_sched_t s = {};
  acquisition_pending_set(&s, 2000u);
  TEST_ASSERT_FALSE(acquisition_pending_active(&s, 1999u, kTimeout));
}

void test_pending_zero_timeout(void) {
  acquisition_tag_sched_t s = {};
  acquisition_pending_set(&s, 500u);
  TEST_ASSERT_TRUE(acquisition_pending_active(&s, 500u, 0u));
  TEST_ASSERT_FALSE(acquisition_pending_active(&s, 501u, 0u));
}

void test_pending_set_again_restarts_the_timeout(void) {
  acquisition_tag_sched_t s = {};
  acquisition_pending_set(&s, 0u);
  acquisition_pending_set(&s, 8000u);
  TEST_ASSERT_TRUE(acquisition_pending_active(&s, 8000u + kTimeout, kTimeout));
}

void test_pending_null_is_safe(void) {
  acquisition_pending_set(NULL, 1u);
  acquisition_pending_clear(NULL);
  acquisition_sched_reset(NULL);
  TEST_ASSERT_FALSE(acquisition_pending_active(NULL, 1u, kTimeout));
  TEST_ASSERT_FALSE(acquisition_take_skipped(NULL));
}

void test_sched_reset_clears_everything(void) {
  acquisition_tag_sched_t s = {};
  acquisition_pending_set(&s, 10u);
  s.skipped = true;
  acquisition_sched_reset(&s);
  TEST_ASSERT_FALSE(s.pending);
  TEST_ASSERT_FALSE(s.skipped);
  TEST_ASSERT_FALSE(acquisition_pending_active(&s, 10u, kTimeout));
}

/* ---------------------------------------------------------- plan one read */

void test_plan_poll_sends(void) {
  acquisition_tag_sched_t s = {};
  fake_decision_t f = {MODBUS_POLL, 0u};
  TEST_ASSERT_EQUAL(ACQ_READ_SEND, acquisition_plan_read(&s, 100u, kTimeout, fake_decide, &f));
  TEST_ASSERT_EQUAL_UINT(1u, f.calls);
  TEST_ASSERT_FALSE(s.skipped);
  // Planning alone does not mark pending: only a successful post does.
  TEST_ASSERT_FALSE(s.pending);
}

void test_plan_probe_sends(void) {
  acquisition_tag_sched_t s = {};
  fake_decision_t f = {MODBUS_PROBE, 0u};
  TEST_ASSERT_EQUAL(ACQ_READ_SEND, acquisition_plan_read(&s, 100u, kTimeout, fake_decide, &f));
  TEST_ASSERT_EQUAL_UINT(1u, f.calls);
  TEST_ASSERT_FALSE(s.skipped);
}

void test_plan_skip_not_sent_and_flagged_invalid(void) {
  acquisition_tag_sched_t s = {};
  fake_decision_t f = {MODBUS_SKIP, 0u};
  TEST_ASSERT_EQUAL(ACQ_READ_SKIP, acquisition_plan_read(&s, 100u, kTimeout, fake_decide, &f));
  TEST_ASSERT_EQUAL_UINT(1u, f.calls);
  TEST_ASSERT_TRUE(s.skipped);
  TEST_ASSERT_FALSE(s.pending);
  TEST_ASSERT_TRUE(acquisition_take_skipped(&s));
  TEST_ASSERT_FALSE(acquisition_take_skipped(&s));  // taken once
}

void test_plan_pending_waits_without_asking_decision(void) {
  // A pending tag is not posted again, and the poll decision is not asked:
  // a PROBE handed out for a read that is not sent would be lost.
  acquisition_tag_sched_t s = {};
  acquisition_pending_set(&s, 100u);
  fake_decision_t f = {MODBUS_PROBE, 0u};
  TEST_ASSERT_EQUAL(ACQ_READ_WAIT, acquisition_plan_read(&s, 200u, kTimeout, fake_decide, &f));
  TEST_ASSERT_EQUAL_UINT(0u, f.calls);
  TEST_ASSERT_TRUE(s.pending);
  TEST_ASSERT_FALSE(s.skipped);
}

void test_plan_pending_waits_until_exact_timeout(void) {
  acquisition_tag_sched_t s = {};
  acquisition_pending_set(&s, 100u);
  fake_decision_t f = {MODBUS_POLL, 0u};
  TEST_ASSERT_EQUAL(ACQ_READ_WAIT, acquisition_plan_read(&s, 100u + kTimeout, kTimeout, fake_decide, &f));
  TEST_ASSERT_EQUAL_UINT(0u, f.calls);
}

void test_plan_pending_timeout_sends_again(void) {
  acquisition_tag_sched_t s = {};
  acquisition_pending_set(&s, 100u);
  fake_decision_t f = {MODBUS_POLL, 0u};
  TEST_ASSERT_EQUAL(ACQ_READ_SEND, acquisition_plan_read(&s, 101u + kTimeout, kTimeout, fake_decide, &f));
  TEST_ASSERT_EQUAL_UINT(1u, f.calls);
  TEST_ASSERT_FALSE(s.pending);
}

void test_plan_pending_timeout_then_skip(void) {
  // The mark times out while the slave is DOWN: not sent, value invalid.
  acquisition_tag_sched_t s = {};
  acquisition_pending_set(&s, 0u);
  fake_decision_t f = {MODBUS_SKIP, 0u};
  TEST_ASSERT_EQUAL(ACQ_READ_SKIP, acquisition_plan_read(&s, kTimeout + 1u, kTimeout, fake_decide, &f));
  TEST_ASSERT_TRUE(s.skipped);
}

void test_plan_response_clears_and_next_scan_sends(void) {
  acquisition_tag_sched_t s = {};
  fake_decision_t f = {MODBUS_POLL, 0u};
  // Scan 1: sent and posted.
  TEST_ASSERT_EQUAL(ACQ_READ_SEND, acquisition_plan_read(&s, 0u, kTimeout, fake_decide, &f));
  acquisition_pending_set(&s, 1u);
  // Scan 2 before the reply: waits.
  TEST_ASSERT_EQUAL(ACQ_READ_WAIT, acquisition_plan_read(&s, 1000u, kTimeout, fake_decide, &f));
  // Reply (value or failure) arrives.
  acquisition_pending_clear(&s);
  // Scan 3: sent again.
  TEST_ASSERT_EQUAL(ACQ_READ_SEND, acquisition_plan_read(&s, 2000u, kTimeout, fake_decide, &f));
  TEST_ASSERT_EQUAL_UINT(2u, f.calls);
}

void test_plan_post_failure_leaves_tag_not_pending(void) {
  // The caller marks pending only after a successful post; a failed post
  // (dispatcher queue full) leaves the tag free for the next scan.
  acquisition_tag_sched_t s = {};
  fake_decision_t f = {MODBUS_POLL, 0u};
  TEST_ASSERT_EQUAL(ACQ_READ_SEND, acquisition_plan_read(&s, 0u, kTimeout, fake_decide, &f));
  TEST_ASSERT_EQUAL(ACQ_READ_SEND, acquisition_plan_read(&s, 1000u, kTimeout, fake_decide, &f));
}

void test_plan_skip_flag_cleared_by_next_plan(void) {
  acquisition_tag_sched_t s = {};
  fake_decision_t f = {MODBUS_SKIP, 0u};
  (void)acquisition_plan_read(&s, 0u, kTimeout, fake_decide, &f);
  TEST_ASSERT_TRUE(s.skipped);
  f.next = MODBUS_PROBE;
  TEST_ASSERT_EQUAL(ACQ_READ_SEND, acquisition_plan_read(&s, 10000u, kTimeout, fake_decide, &f));
  TEST_ASSERT_FALSE(s.skipped);
}

void test_plan_probe_sent_once_per_period(void) {
  // A DOWN slave with two tags: the first planned read gets the PROBE and is
  // sent (and becomes pending); the second gets SKIP. Next scan: the probing
  // tag waits for its reply without asking, the other gets SKIP again.
  acquisition_tag_sched_t a = {}, b = {};
  fake_decision_t f = {MODBUS_PROBE, 0u};
  TEST_ASSERT_EQUAL(ACQ_READ_SEND, acquisition_plan_read(&a, 0u, kTimeout, fake_decide, &f));
  acquisition_pending_set(&a, 0u);
  f.next = MODBUS_SKIP;  // probe consumed
  TEST_ASSERT_EQUAL(ACQ_READ_SKIP, acquisition_plan_read(&b, 0u, kTimeout, fake_decide, &f));
  TEST_ASSERT_EQUAL(ACQ_READ_WAIT, acquisition_plan_read(&a, 1000u, kTimeout, fake_decide, &f));
  TEST_ASSERT_EQUAL(ACQ_READ_SKIP, acquisition_plan_read(&b, 1000u, kTimeout, fake_decide, &f));
  TEST_ASSERT_EQUAL_UINT(3u, f.calls);  // the waiting read did not ask
}

void test_plan_null_decision_polls(void) {
  acquisition_tag_sched_t s = {};
  TEST_ASSERT_EQUAL(ACQ_READ_SEND, acquisition_plan_read(&s, 0u, kTimeout, NULL, NULL));
}

void test_plan_unknown_decision_sends(void) {
  acquisition_tag_sched_t s = {};
  fake_decision_t f = {(modbus_poll_t)77, 0u};
  TEST_ASSERT_EQUAL(ACQ_READ_SEND, acquisition_plan_read(&s, 0u, kTimeout, fake_decide, &f));
  TEST_ASSERT_FALSE(s.skipped);
}

void test_plan_null_state_never_pending(void) {
  fake_decision_t f = {MODBUS_SKIP, 0u};
  TEST_ASSERT_EQUAL(ACQ_READ_SKIP, acquisition_plan_read(NULL, 0u, kTimeout, fake_decide, &f));
  f.next = MODBUS_POLL;
  TEST_ASSERT_EQUAL(ACQ_READ_SEND, acquisition_plan_read(NULL, 0u, kTimeout, fake_decide, &f));
}

/* ---------------------------------------------------------- slave set */

void test_slave_set_add_has_bounds(void) {
  acquisition_slave_set_t set;
  acquisition_slave_set_clear(&set);
  TEST_ASSERT_TRUE(acquisition_slave_set_empty(&set));
  acquisition_slave_set_add(&set, 0u);
  acquisition_slave_set_add(&set, 7u);
  acquisition_slave_set_add(&set, 8u);
  acquisition_slave_set_add(&set, 247u);
  acquisition_slave_set_add(&set, 255u);
  TEST_ASSERT_FALSE(acquisition_slave_set_empty(&set));
  TEST_ASSERT_TRUE(acquisition_slave_set_has(&set, 0u));
  TEST_ASSERT_TRUE(acquisition_slave_set_has(&set, 7u));
  TEST_ASSERT_TRUE(acquisition_slave_set_has(&set, 8u));
  TEST_ASSERT_TRUE(acquisition_slave_set_has(&set, 247u));
  TEST_ASSERT_TRUE(acquisition_slave_set_has(&set, 255u));
  TEST_ASSERT_FALSE(acquisition_slave_set_has(&set, 1u));
  TEST_ASSERT_FALSE(acquisition_slave_set_has(&set, 9u));
  TEST_ASSERT_FALSE(acquisition_slave_set_has(&set, 246u));
  TEST_ASSERT_FALSE(acquisition_slave_set_has(&set, 254u));
  acquisition_slave_set_clear(&set);
  TEST_ASSERT_TRUE(acquisition_slave_set_empty(&set));
  TEST_ASSERT_FALSE(acquisition_slave_set_has(&set, 255u));
}

void test_slave_set_null_is_safe(void) {
  acquisition_slave_set_clear(NULL);
  acquisition_slave_set_add(NULL, 1u);
  TEST_ASSERT_FALSE(acquisition_slave_set_has(NULL, 1u));
  TEST_ASSERT_TRUE(acquisition_slave_set_empty(NULL));
}

/* ---------------------------------------------------------- DOWN sweep */

void test_sweep_due_before_first_sweep(void) {
  acquisition_down_sweep_t s = {};
  TEST_ASSERT_TRUE(acquisition_down_sweep_due(&s, 0u));  // generation 0 too
  TEST_ASSERT_TRUE(acquisition_down_sweep_due(&s, 5u));
}

void test_sweep_not_due_after_done_same_generation(void) {
  acquisition_down_sweep_t s = {};
  acquisition_down_sweep_done(&s, 3u);
  TEST_ASSERT_FALSE(acquisition_down_sweep_due(&s, 3u));
}

void test_sweep_due_on_any_generation_change(void) {
  acquisition_down_sweep_t s = {};
  acquisition_down_sweep_done(&s, 3u);
  TEST_ASSERT_TRUE(acquisition_down_sweep_due(&s, 4u));
  TEST_ASSERT_TRUE(acquisition_down_sweep_due(&s, 2u));
}

void test_sweep_generation_wrap(void) {
  acquisition_down_sweep_t s = {};
  acquisition_down_sweep_done(&s, UINT32_MAX);
  TEST_ASSERT_TRUE(acquisition_down_sweep_due(&s, 0u));
  acquisition_down_sweep_done(&s, 0u);
  TEST_ASSERT_FALSE(acquisition_down_sweep_due(&s, 0u));
}

void test_sweep_lock_timeout_retries_next_pass(void) {
  // The caller does not call _done on a lock timeout: still due next pass.
  acquisition_down_sweep_t s = {};
  acquisition_down_sweep_done(&s, 1u);
  TEST_ASSERT_TRUE(acquisition_down_sweep_due(&s, 2u));  // sweep attempted, lock timed out
  TEST_ASSERT_TRUE(acquisition_down_sweep_due(&s, 2u));  // next pass: retried
}

void test_sweep_null_is_due(void) {
  acquisition_down_sweep_done(NULL, 1u);
  TEST_ASSERT_TRUE(acquisition_down_sweep_due(NULL, 1u));
}

static tag_config_t make_tag(tag_source_t source, uint8_t slaveId) {
  tag_config_t t;
  memset(&t, 0, sizeof(t));
  t.source = source;
  t.access = TAG_ACCESS_READ_ONLY;
  if (source == TAG_SOURCE_MODBUS) t.sourceConfig.modbus.slaveId = slaveId;
  return t;
}

void test_sweep_hits_modbus_tag_of_down_slave(void) {
  acquisition_slave_set_t down = {};
  acquisition_slave_set_add(&down, 5u);
  tag_config_t a = make_tag(TAG_SOURCE_MODBUS, 5u);
  tag_config_t b = make_tag(TAG_SOURCE_MODBUS, 6u);
  TEST_ASSERT_TRUE(acquisition_down_sweep_hits(&a, &down));
  TEST_ASSERT_FALSE(acquisition_down_sweep_hits(&b, &down));
}

void test_sweep_ignores_non_modbus_tags(void) {
  acquisition_slave_set_t down = {};
  acquisition_slave_set_add(&down, 0u);  // union bytes of other sources read as 0
  tag_config_t sys = make_tag(TAG_SOURCE_SYSTEM, 0u);
  tag_config_t can = make_tag(TAG_SOURCE_CAN, 0u);
  TEST_ASSERT_FALSE(acquisition_down_sweep_hits(&sys, &down));
  TEST_ASSERT_FALSE(acquisition_down_sweep_hits(&can, &down));
}

void test_sweep_hits_null_safe(void) {
  acquisition_slave_set_t down = {};
  tag_config_t a = make_tag(TAG_SOURCE_MODBUS, 1u);
  TEST_ASSERT_FALSE(acquisition_down_sweep_hits(NULL, &down));
  TEST_ASSERT_FALSE(acquisition_down_sweep_hits(&a, NULL));
}

/* ---------------------------------------------------------- went-down latch (ISS-048) */

void test_slave_set_merge_is_union(void) {
  acquisition_slave_set_t a = {};
  acquisition_slave_set_t b = {};
  acquisition_slave_set_add(&a, 1u);
  acquisition_slave_set_add(&b, 2u);
  acquisition_slave_set_add(&b, 255u);
  acquisition_slave_set_merge(&a, &b);
  TEST_ASSERT_TRUE(acquisition_slave_set_has(&a, 1u));
  TEST_ASSERT_TRUE(acquisition_slave_set_has(&a, 2u));
  TEST_ASSERT_TRUE(acquisition_slave_set_has(&a, 255u));
  TEST_ASSERT_FALSE(acquisition_slave_set_has(&a, 3u));
  TEST_ASSERT_FALSE(acquisition_slave_set_has(&b, 1u));  // src untouched
}

void test_slave_set_merge_null_safe(void) {
  acquisition_slave_set_t a = {};
  acquisition_slave_set_merge(NULL, &a);
  acquisition_slave_set_merge(&a, NULL);
  TEST_ASSERT_TRUE(acquisition_slave_set_empty(&a));
}

void test_slave_set_has_bitmap_layout(void) {
  // Same layout as modbus_take_went_down(): bit id & 7 of byte id >> 3.
  TEST_ASSERT_EQUAL_UINT32(MODBUS_SLAVE_BITMAP_BYTES, sizeof(((acquisition_slave_set_t*)0)->bits));
  acquisition_slave_set_t s = {};
  s.bits[17u >> 3] = (uint8_t)(1u << (17u & 7u));
  TEST_ASSERT_TRUE(acquisition_slave_set_has(&s, 17u));
}

void test_sweep_due_while_went_down_bits_kept(void) {
  acquisition_down_sweep_t s = {};
  acquisition_down_sweep_done(&s, 4u);
  TEST_ASSERT_FALSE(acquisition_down_sweep_due(&s, 4u));
  // Bits taken from modbus on a pass whose lock timed out: due with the same generation.
  acquisition_slave_set_add(&s.wentDown, 7u);
  TEST_ASSERT_TRUE(acquisition_down_sweep_due(&s, 4u));
}

void test_sweep_done_clears_kept_bits(void) {
  acquisition_down_sweep_t s = {};
  acquisition_slave_set_add(&s.wentDown, 7u);
  acquisition_down_sweep_done(&s, 4u);
  TEST_ASSERT_TRUE(acquisition_slave_set_empty(&s.wentDown));
  TEST_ASSERT_FALSE(acquisition_down_sweep_due(&s, 4u));
}

void test_sweep_restart_keeps_bits_and_forces_sweep(void) {
  acquisition_down_sweep_t s = {};
  acquisition_down_sweep_done(&s, 4u);
  acquisition_slave_set_add(&s.wentDown, 9u);
  acquisition_down_sweep_restart(&s);
  TEST_ASSERT_TRUE(acquisition_slave_set_has(&s.wentDown, 9u));
  acquisition_slave_set_clear(&s.wentDown);
  TEST_ASSERT_TRUE(acquisition_down_sweep_due(&s, 4u));  // first pass of the new run
  acquisition_down_sweep_restart(NULL);
}

/* Registry of the sweep tests and a fake "DOWN now" answer. */
static tag_config_t gSweepTags[5];
static const tag_config_t* sweep_tag_at(uint16_t i) {
  if (i == 3u) return NULL;  // a hole in the registry
  return (i < 5u) ? &gSweepTags[i] : NULL;
}

typedef struct {
  acquisition_slave_set_t down;
  unsigned calls[256];
} fake_down_t;

static bool fake_is_down(uint8_t slaveId, void* ctx) {
  fake_down_t* f = (fake_down_t*)ctx;
  f->calls[slaveId]++;
  return acquisition_slave_set_has(&f->down, slaveId);
}

static void sweep_registry(void) {
  gSweepTags[0] = make_tag(TAG_SOURCE_MODBUS, 1u);
  gSweepTags[1] = make_tag(TAG_SOURCE_MODBUS, 1u);
  gSweepTags[2] = make_tag(TAG_SOURCE_MODBUS, 2u);
  gSweepTags[3] = make_tag(TAG_SOURCE_MODBUS, 3u);  // not reachable (hole)
  gSweepTags[4] = make_tag(TAG_SOURCE_SYSTEM, 0u);
}

void test_sweep_targets_down_now(void) {
  sweep_registry();
  fake_down_t f;
  memset(&f, 0, sizeof(f));
  acquisition_slave_set_add(&f.down, 2u);
  acquisition_down_sweep_t s = {};
  acquisition_slave_set_t out;
  memset(&out, 0xFF, sizeof(out));  // cleared first
  acquisition_down_sweep_targets(&s, sweep_tag_at, 5u, fake_is_down, &f, &out);
  TEST_ASSERT_TRUE(acquisition_slave_set_has(&out, 2u));
  TEST_ASSERT_FALSE(acquisition_slave_set_has(&out, 1u));
  TEST_ASSERT_FALSE(acquisition_slave_set_has(&out, 0u));
}

void test_sweep_targets_include_kept_went_down_even_if_up(void) {
  sweep_registry();
  fake_down_t f;
  memset(&f, 0, sizeof(f));  // nobody DOWN now
  acquisition_down_sweep_t s = {};
  acquisition_slave_set_add(&s.wentDown, 1u);  // went DOWN and came back
  acquisition_slave_set_t out;
  acquisition_down_sweep_targets(&s, sweep_tag_at, 5u, fake_is_down, &f, &out);
  TEST_ASSERT_TRUE(acquisition_slave_set_has(&out, 1u));
  TEST_ASSERT_FALSE(acquisition_slave_set_has(&out, 2u));
  TEST_ASSERT_TRUE(acquisition_slave_set_has(&s.wentDown, 1u));  // kept until _done
}

void test_sweep_targets_ask_each_slave_once(void) {
  sweep_registry();
  fake_down_t f;
  memset(&f, 0, sizeof(f));
  acquisition_slave_set_t out;
  acquisition_down_sweep_targets(NULL, sweep_tag_at, 5u, fake_is_down, &f, &out);
  TEST_ASSERT_EQUAL_UINT(1u, f.calls[1]);  // two tags, one question
  TEST_ASSERT_EQUAL_UINT(1u, f.calls[2]);
  TEST_ASSERT_EQUAL_UINT(0u, f.calls[3]);  // NULL entry skipped
  TEST_ASSERT_EQUAL_UINT(0u, f.calls[0]);  // non-Modbus tag not asked
}

void test_sweep_targets_null_safe(void) {
  acquisition_down_sweep_t s = {};
  acquisition_slave_set_add(&s.wentDown, 4u);
  acquisition_slave_set_t out;
  acquisition_down_sweep_targets(&s, NULL, 5u, fake_is_down, NULL, &out);
  TEST_ASSERT_TRUE(acquisition_slave_set_has(&out, 4u));  // kept bits still count
  acquisition_down_sweep_targets(&s, sweep_tag_at, 5u, NULL, NULL, &out);
  TEST_ASSERT_TRUE(acquisition_slave_set_has(&out, 4u));
  acquisition_down_sweep_targets(&s, sweep_tag_at, 5u, fake_is_down, NULL, NULL);
}

void test_sweep_invalidate_valid_tag_of_target(void) {
  tag_config_t cfg = make_tag(TAG_SOURCE_MODBUS, 5u);
  tag_runtime_t rt;
  memset(&rt, 0, sizeof(rt));
  rt.config = &cfg;
  rt.valid = true;
  rt.timestamp = 1234u;
  acquisition_slave_set_t targets = {};
  acquisition_slave_set_add(&targets, 5u);
  TEST_ASSERT_TRUE(acquisition_down_sweep_invalidate(&rt, &targets));
  TEST_ASSERT_FALSE(rt.valid);
  TEST_ASSERT_EQUAL_UINT32(1234u, rt.timestamp);
  TEST_ASSERT_FALSE(acquisition_down_sweep_invalidate(&rt, &targets));  // already invalid
}

void test_sweep_invalidate_leaves_others(void) {
  tag_config_t cfg = make_tag(TAG_SOURCE_MODBUS, 6u);
  tag_config_t sys = make_tag(TAG_SOURCE_SYSTEM, 0u);
  tag_runtime_t rt;
  memset(&rt, 0, sizeof(rt));
  rt.config = &cfg;
  rt.valid = true;
  acquisition_slave_set_t targets = {};
  acquisition_slave_set_add(&targets, 5u);
  acquisition_slave_set_add(&targets, 0u);
  TEST_ASSERT_FALSE(acquisition_down_sweep_invalidate(&rt, &targets));
  TEST_ASSERT_TRUE(rt.valid);
  rt.config = &sys;
  TEST_ASSERT_FALSE(acquisition_down_sweep_invalidate(&rt, &targets));
  rt.config = NULL;
  TEST_ASSERT_FALSE(acquisition_down_sweep_invalidate(&rt, &targets));
  TEST_ASSERT_FALSE(acquisition_down_sweep_invalidate(NULL, &targets));
  TEST_ASSERT_FALSE(acquisition_down_sweep_invalidate(&rt, NULL));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_pending_zero_initialised_is_idle);
  RUN_TEST(test_pending_set_then_active);
  RUN_TEST(test_pending_clear_on_response);
  RUN_TEST(test_pending_clear_when_idle_stays_idle);
  RUN_TEST(test_pending_exactly_timeout_old_still_pending);
  RUN_TEST(test_pending_one_ms_past_timeout_cleared);
  RUN_TEST(test_pending_across_millis_wrap);
  RUN_TEST(test_pending_since_in_future_reads_as_old);
  RUN_TEST(test_pending_zero_timeout);
  RUN_TEST(test_pending_set_again_restarts_the_timeout);
  RUN_TEST(test_pending_null_is_safe);
  RUN_TEST(test_sched_reset_clears_everything);
  RUN_TEST(test_plan_poll_sends);
  RUN_TEST(test_plan_probe_sends);
  RUN_TEST(test_plan_skip_not_sent_and_flagged_invalid);
  RUN_TEST(test_plan_pending_waits_without_asking_decision);
  RUN_TEST(test_plan_pending_waits_until_exact_timeout);
  RUN_TEST(test_plan_pending_timeout_sends_again);
  RUN_TEST(test_plan_pending_timeout_then_skip);
  RUN_TEST(test_plan_response_clears_and_next_scan_sends);
  RUN_TEST(test_plan_post_failure_leaves_tag_not_pending);
  RUN_TEST(test_plan_skip_flag_cleared_by_next_plan);
  RUN_TEST(test_plan_probe_sent_once_per_period);
  RUN_TEST(test_plan_null_decision_polls);
  RUN_TEST(test_plan_unknown_decision_sends);
  RUN_TEST(test_plan_null_state_never_pending);
  RUN_TEST(test_slave_set_add_has_bounds);
  RUN_TEST(test_slave_set_null_is_safe);
  RUN_TEST(test_sweep_due_before_first_sweep);
  RUN_TEST(test_sweep_not_due_after_done_same_generation);
  RUN_TEST(test_sweep_due_on_any_generation_change);
  RUN_TEST(test_sweep_generation_wrap);
  RUN_TEST(test_sweep_lock_timeout_retries_next_pass);
  RUN_TEST(test_sweep_null_is_due);
  RUN_TEST(test_sweep_hits_modbus_tag_of_down_slave);
  RUN_TEST(test_sweep_ignores_non_modbus_tags);
  RUN_TEST(test_sweep_hits_null_safe);
  RUN_TEST(test_slave_set_merge_is_union);
  RUN_TEST(test_slave_set_merge_null_safe);
  RUN_TEST(test_slave_set_has_bitmap_layout);
  RUN_TEST(test_sweep_due_while_went_down_bits_kept);
  RUN_TEST(test_sweep_done_clears_kept_bits);
  RUN_TEST(test_sweep_restart_keeps_bits_and_forces_sweep);
  RUN_TEST(test_sweep_targets_down_now);
  RUN_TEST(test_sweep_targets_include_kept_went_down_even_if_up);
  RUN_TEST(test_sweep_targets_ask_each_slave_once);
  RUN_TEST(test_sweep_targets_null_safe);
  RUN_TEST(test_sweep_invalidate_valid_tag_of_target);
  RUN_TEST(test_sweep_invalidate_leaves_others);
  return UNITY_END();
}
