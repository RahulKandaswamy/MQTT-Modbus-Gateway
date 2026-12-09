// Host-side test of ISS-048 end to end, without hardware: the real per-slave
// health (modbus_health: record, fail kind, went-DOWN latch) feeding the real
// acquisition rules (acquisition_apply_response, the DOWN sweep helpers of
// acquisition_sched). A slave's timeouts are temporary failures, so its tags
// keep their values; 3 in a row take the slave DOWN, and the sweep then marks
// its tags invalid, also when the slave came back UP before the sweep ran.
// Run with:  pio test -e native -f test_acquisition_hold

#include <stdint.h>
#include <string.h>
#include <unity.h>

#include "acquisition_result.h"
#include "acquisition_sched.h"
#include "modbus_health.h"

/* Registry: tags 0 and 1 on slave 1, tag 2 on slave 2. */
#define TAGS 3u
static tag_config_t gTags[TAGS];
static tag_runtime_t gRt[TAGS];
static modbus_health_t gHealth;
static acquisition_down_sweep_t gSweep;

static const tag_config_t* tag_at(uint16_t i) { return (i < TAGS) ? &gTags[i] : NULL; }

static bool health_is_down(uint8_t slaveId, void* ctx) {
  return modbus_health_is_down((const modbus_health_t*)ctx, slaveId);
}

static void make_tag(uint16_t i, uint32_t tagId, uint8_t slaveId) {
  memset(&gTags[i], 0, sizeof(gTags[i]));
  gTags[i].tagId = tagId;
  gTags[i].source = TAG_SOURCE_MODBUS;
  gTags[i].access = TAG_ACCESS_READ_ONLY;
  gTags[i].dataType = TAG_UINT16;
  gTags[i].sourceConfig.modbus.slaveId = slaveId;
  gTags[i].sourceConfig.modbus.functionCode = 3u;
  gTags[i].sourceConfig.modbus.quantity = 1u;
  gTags[i].sourceConfig.modbus.wordOrder = WORD_ABCD;
  memset(&gRt[i], 0, sizeof(gRt[i]));
  gRt[i].config = &gTags[i];
}

void setUp(void) {
  make_tag(0, 100u, 1u);
  make_tag(1, 101u, 1u);
  make_tag(2, 200u, 2u);
  modbus_health_reset(&gHealth);
  TEST_ASSERT_TRUE(modbus_health_add_slave(&gHealth, 1u));
  TEST_ASSERT_TRUE(modbus_health_add_slave(&gHealth, 2u));
  memset(&gSweep, 0, sizeof(gSweep));
}
void tearDown(void) {}

/* A good reply for tag i: health ANSWER, then the acquisition rule. */
static void good_reply(uint16_t i, uint16_t v, uint32_t nowMs) {
  modbus_health_record(&gHealth, gTags[i].sourceConfig.modbus.slaveId, MODBUS_OUTCOME_ANSWER, 0u,
                       nowMs, NULL);
  tag_value_t value;
  memset(&value, 0, sizeof(value));
  value.u16v = v;
  TEST_ASSERT_EQUAL(ACQ_APPLY_STORED, acquisition_apply_response(&gRt[i], SYS_OK, false, &value, nowMs));
}

/* A timeout for tag i as on_modbus_error reports it: health NO_REPLY, the fail
 * kind from the modbus tables, then the acquisition rule. */
static acquisition_apply_t timeout_reply(uint16_t i, uint32_t nowMs) {
  const uint8_t slaveId = gTags[i].sourceConfig.modbus.slaveId;
  modbus_health_record(&gHealth, slaveId, MODBUS_OUTCOME_NO_REPLY, MODBUS_ERR_TIMEOUT, nowMs, NULL);
  const bool temporary = modbus_health_fail_temporary(
      &gHealth, &gTags[i], modbus_fail_is_temporary_error(MODBUS_ERR_TIMEOUT));
  TEST_ASSERT_TRUE_MESSAGE(temporary, "a timeout of a tracked slave is temporary");
  return acquisition_apply_response(&gRt[i], SYS_ERR_FAIL, temporary, NULL, nowMs);
}

/* One sweep pass in the order of acquisition_sweep_down(). lockOk = false: the
 * tag_runtime lock timed out (nothing applied, nothing recorded). True if it
 * applied a sweep. */
static bool sweep_pass(bool lockOk) {
  const uint32_t generation = modbus_health_generation(&gHealth);
  if (!acquisition_down_sweep_due(&gSweep, generation)) return false;
  (void)modbus_health_take_went_down(&gHealth, gSweep.wentDown.bits);
  acquisition_slave_set_t targets;
  acquisition_down_sweep_targets(&gSweep, tag_at, TAGS, health_is_down, &gHealth, &targets);
  if (acquisition_slave_set_empty(&targets)) {
    acquisition_down_sweep_done(&gSweep, generation);
    return false;
  }
  if (!lockOk) return false;
  for (uint16_t i = 0; i < TAGS; i++) (void)acquisition_down_sweep_invalidate(&gRt[i], &targets);
  acquisition_down_sweep_done(&gSweep, generation);
  return true;
}

static void all_good(uint32_t nowMs) {
  for (uint16_t i = 0; i < TAGS; i++) good_reply(i, (uint16_t)(10u + i), nowMs);
  (void)sweep_pass(true);  // first pass of the run: nothing DOWN
}

void test_timeouts_hold_values_until_slave_down(void) {
  all_good(1000u);
  // Two timeouts: slave 1 still UP, values held.
  TEST_ASSERT_EQUAL(ACQ_APPLY_KEPT, timeout_reply(0, 2000u));
  TEST_ASSERT_EQUAL(ACQ_APPLY_KEPT, timeout_reply(1, 2100u));
  TEST_ASSERT_FALSE(modbus_health_is_down(&gHealth, 1u));
  TEST_ASSERT_FALSE(sweep_pass(true));
  TEST_ASSERT_TRUE(gRt[0].valid);
  TEST_ASSERT_TRUE(gRt[1].valid);
  TEST_ASSERT_EQUAL_UINT16(10u, gRt[0].value.u16v);
}

void test_three_timeouts_down_and_sweep_invalidates(void) {
  all_good(1000u);
  timeout_reply(0, 2000u);
  timeout_reply(1, 2100u);
  // The third timeout takes slave 1 DOWN; the response rule still holds the value.
  TEST_ASSERT_EQUAL(ACQ_APPLY_KEPT, timeout_reply(0, 3000u));
  TEST_ASSERT_TRUE(modbus_health_is_down(&gHealth, 1u));
  TEST_ASSERT_TRUE(gRt[0].valid);
  // The sweep applies "DOWN means invalid".
  TEST_ASSERT_TRUE(sweep_pass(true));
  TEST_ASSERT_FALSE(gRt[0].valid);
  TEST_ASSERT_FALSE(gRt[1].valid);
  TEST_ASSERT_TRUE(gRt[2].valid);  // slave 2 untouched
  // Nothing left to do until the next transition.
  TEST_ASSERT_FALSE(acquisition_down_sweep_due(&gSweep, modbus_health_generation(&gHealth)));
}

void test_slave_up_again_before_sweep_still_invalidates(void) {
  all_good(1000u);
  timeout_reply(0, 2000u);
  timeout_reply(1, 2100u);
  timeout_reply(0, 3000u);  // DOWN
  // The next queued request of slave 1 is answered ~25 ms later: UP again
  // before the acquisition task swept.
  modbus_health_record(&gHealth, 1u, MODBUS_OUTCOME_ANSWER, 0u, 3025u, NULL);
  TEST_ASSERT_FALSE(modbus_health_is_down(&gHealth, 1u));
  TEST_ASSERT_TRUE(gRt[1].valid);  // held value of a slave that was DOWN
  // The went-DOWN latch still names slave 1.
  TEST_ASSERT_TRUE(sweep_pass(true));
  TEST_ASSERT_FALSE(gRt[0].valid);
  TEST_ASSERT_FALSE(gRt[1].valid);
  TEST_ASSERT_TRUE(gRt[2].valid);
  // The next good reply makes a tag valid again; no further sweep.
  good_reply(1, 77u, 4000u);
  TEST_ASSERT_TRUE(gRt[1].valid);
  TEST_ASSERT_FALSE(sweep_pass(true));
  TEST_ASSERT_TRUE(gRt[1].valid);
}

void test_lock_timeout_keeps_taken_bits_for_next_pass(void) {
  all_good(1000u);
  timeout_reply(0, 2000u);
  timeout_reply(1, 2100u);
  timeout_reply(0, 3000u);  // DOWN
  modbus_health_record(&gHealth, 1u, MODBUS_OUTCOME_ANSWER, 0u, 3025u, NULL);  // UP again
  // Pass 1: bits taken from modbus, lock timed out: nothing applied.
  TEST_ASSERT_FALSE(sweep_pass(false));
  TEST_ASSERT_TRUE(gRt[0].valid);
  // Modbus has handed the bit out; only gSweep still has it.
  uint8_t again[MODBUS_SLAVE_BITMAP_BYTES];
  memset(again, 0, sizeof(again));
  TEST_ASSERT_FALSE(modbus_health_take_went_down(&gHealth, again));
  TEST_ASSERT_TRUE(acquisition_slave_set_has(&gSweep.wentDown, 1u));
  // Pass 2: applied, although slave 1 is UP and the generation did not change since pass 1.
  TEST_ASSERT_TRUE(sweep_pass(true));
  TEST_ASSERT_FALSE(gRt[0].valid);
  TEST_ASSERT_FALSE(gRt[1].valid);
  TEST_ASSERT_TRUE(gRt[2].valid);
  TEST_ASSERT_TRUE(acquisition_slave_set_empty(&gSweep.wentDown));
}

void test_exception_invalidates_at_once_without_down(void) {
  all_good(1000u);
  // An exception reply: the slave is alive (REFUSED), the failure is final.
  modbus_health_record(&gHealth, 1u, MODBUS_OUTCOME_REFUSED, MODBUS_ERR_ILLEGAL_DATA_ADDRESS, 2000u,
                       NULL);
  const bool temporary = modbus_health_fail_temporary(
      &gHealth, &gTags[0], modbus_fail_is_temporary_error(MODBUS_ERR_ILLEGAL_DATA_ADDRESS));
  TEST_ASSERT_FALSE(temporary);
  TEST_ASSERT_EQUAL(ACQ_APPLY_INVALIDATED,
                    acquisition_apply_response(&gRt[0], SYS_ERR_FAIL, temporary, NULL, 2000u));
  TEST_ASSERT_FALSE(modbus_health_is_down(&gHealth, 1u));
  TEST_ASSERT_TRUE(gRt[1].valid);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_timeouts_hold_values_until_slave_down);
  RUN_TEST(test_three_timeouts_down_and_sweep_invalidates);
  RUN_TEST(test_slave_up_again_before_sweep_still_invalidates);
  RUN_TEST(test_lock_timeout_keeps_taken_bits_for_next_pass);
  RUN_TEST(test_exception_invalidates_at_once_without_down);
  return UNITY_END();
}
