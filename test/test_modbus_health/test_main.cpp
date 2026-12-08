// Host-side unit tests for the per-slave Modbus health (ISS-010).
// Run with:  pio test -e native -f test_modbus_health

#include <stdint.h>
#include <string.h>
#include <unity.h>

#include "modbus_health.h"

static modbus_health_t h;

void setUp(void) { modbus_health_reset(&h); }
void tearDown(void) {}

/* ------------------------------------------------------------ helpers */

static modbus_health_transition_t rec(uint8_t slave, modbus_outcome_t o, uint8_t code, uint32_t now) {
  modbus_health_transition_t t;
  memset(&t, 0xA5, sizeof(t));  // every field must be written
  modbus_health_record(&h, slave, o, code, now, &t);
  return t;
}

static modbus_health_transition_t timeout(uint8_t slave, uint32_t now) {
  return rec(slave, MODBUS_OUTCOME_NO_REPLY, MODBUS_ERR_TIMEOUT, now);
}

static modbus_health_transition_t answer(uint8_t slave, uint32_t now) {
  return rec(slave, MODBUS_OUTCOME_ANSWER, 0, now);
}

/* Takes a tracked slave DOWN at `now` with three timeouts. */
static void take_down(uint8_t slave, uint32_t now) {
  timeout(slave, now);
  timeout(slave, now);
  modbus_health_transition_t t = timeout(slave, now);
  TEST_ASSERT_EQUAL(MODBUS_HEALTH_WENT_DOWN, t.change);
}

/* ------------------------------------------------------------ classification */

void test_classify_exceptions_01_to_08_are_alive(void) {
  for (uint8_t c = 0x01; c <= 0x08; c++) {
    TEST_ASSERT_EQUAL_MESSAGE(MODBUS_OUTCOME_REFUSED, modbus_health_classify_error(c),
                              modbus_health_error_name(c));
  }
}

void test_classify_no_reply_codes(void) {
  TEST_ASSERT_EQUAL(MODBUS_OUTCOME_NO_REPLY, modbus_health_classify_error(MODBUS_ERR_TIMEOUT));
  TEST_ASSERT_EQUAL(MODBUS_OUTCOME_NO_REPLY, modbus_health_classify_error(MODBUS_ERR_GATEWAY_PATH_UNAVAIL));
  TEST_ASSERT_EQUAL(MODBUS_OUTCOME_NO_REPLY, modbus_health_classify_error(MODBUS_ERR_GATEWAY_TARGET_NO_RESP));
  TEST_ASSERT_EQUAL(MODBUS_OUTCOME_NO_REPLY, modbus_health_classify_error(MODBUS_ERR_IP_CONNECTION_FAILED));
}

void test_classify_bad_reply_codes(void) {
  const uint8_t codes[] = {MODBUS_ERR_CRC_ERROR,        MODBUS_ERR_FC_MISMATCH,
                           MODBUS_ERR_SERVER_ID_MISMATCH, MODBUS_ERR_PACKET_LENGTH_ERROR,
                           MODBUS_ERR_TCP_HEAD_MISMATCH, MODBUS_ERR_ASCII_FRAME_ERR,
                           MODBUS_ERR_ASCII_CRC_ERR,     MODBUS_ERR_ASCII_INVALID_CHAR,
                           MODBUS_ERR_UNDEFINED_ERROR};
  for (size_t i = 0; i < sizeof(codes); i++) {
    TEST_ASSERT_EQUAL_MESSAGE(MODBUS_OUTCOME_BAD_REPLY, modbus_health_classify_error(codes[i]),
                              modbus_health_error_name(codes[i]));
  }
}

void test_classify_local_codes_say_nothing(void) {
  const uint8_t codes[] = {MODBUS_ERR_SUCCESS,           MODBUS_ERR_INVALID_SERVER,
                           MODBUS_ERR_PARAMETER_COUNT_ERROR, MODBUS_ERR_PARAMETER_LIMIT_ERROR,
                           MODBUS_ERR_REQUEST_QUEUE_FULL, MODBUS_ERR_ILLEGAL_IP_OR_PORT,
                           MODBUS_ERR_EMPTY_MESSAGE,     MODBUS_ERR_BROADCAST_ERROR};
  for (size_t i = 0; i < sizeof(codes); i++) {
    TEST_ASSERT_EQUAL_MESSAGE(MODBUS_OUTCOME_LOCAL, modbus_health_classify_error(codes[i]),
                              modbus_health_error_name(codes[i]));
  }
}

void test_classify_every_code_by_range(void) {
  // Unnamed codes: below 0xE0 only a slave's exception reply carries them
  // (alive), from 0xE0 up an unknown library error (against the slave).
  for (unsigned c = 0; c <= 0xFF; c++) {
    const modbus_outcome_t o = modbus_health_classify_error((uint8_t)c);
    const bool named = strcmp(modbus_health_error_name((uint8_t)c), "EXCEPTION") != 0 &&
                       strcmp(modbus_health_error_name((uint8_t)c), "UNKNOWN") != 0;
    if (named) continue;
    TEST_ASSERT_EQUAL_MESSAGE(c < 0xE0 ? MODBUS_OUTCOME_REFUSED : MODBUS_OUTCOME_BAD_REPLY, o,
                              "unnamed code");
  }
  TEST_ASSERT_EQUAL(MODBUS_OUTCOME_REFUSED, modbus_health_classify_error(0x09));
  TEST_ASSERT_EQUAL(MODBUS_OUTCOME_REFUSED, modbus_health_classify_error(0x0C));
  TEST_ASSERT_EQUAL(MODBUS_OUTCOME_REFUSED, modbus_health_classify_error(0xDF));
  TEST_ASSERT_EQUAL(MODBUS_OUTCOME_BAD_REPLY, modbus_health_classify_error(0xF1));
  TEST_ASSERT_EQUAL(MODBUS_OUTCOME_BAD_REPLY, modbus_health_classify_error(0xFE));
}

void test_error_names(void) {
  TEST_ASSERT_EQUAL_STRING("TIMEOUT", modbus_health_error_name(0xE0));
  TEST_ASSERT_EQUAL_STRING("CRC_ERROR", modbus_health_error_name(0xE2));
  TEST_ASSERT_EQUAL_STRING("ILLEGAL_DATA_ADDRESS", modbus_health_error_name(0x02));
  TEST_ASSERT_EQUAL_STRING("GATEWAY_TARGET_NO_RESP", modbus_health_error_name(0x0B));
  TEST_ASSERT_EQUAL_STRING("EXCEPTION", modbus_health_error_name(0x09));
  TEST_ASSERT_EQUAL_STRING("UNKNOWN", modbus_health_error_name(0xF5));
}

void test_classify_decode_results(void) {
  TEST_ASSERT_EQUAL(MODBUS_OUTCOME_ANSWER, modbus_health_classify_decode(MODBUS_DECODE_OK));
  TEST_ASSERT_EQUAL(MODBUS_OUTCOME_ANSWER, modbus_health_classify_decode(MODBUS_DECODE_WRITE_ECHO));
  const modbus_decode_result_t rejected[] = {
      MODBUS_DECODE_EXCEPTION, MODBUS_DECODE_BAD_FC,    MODBUS_DECODE_BAD_QUANTITY,
      MODBUS_DECODE_BAD_TYPE,  MODBUS_DECODE_BAD_ORDER, MODBUS_DECODE_SHORT,
      MODBUS_DECODE_LONG,      MODBUS_DECODE_BYTECOUNT, MODBUS_DECODE_BAD_PARAM,
      MODBUS_DECODE_NOT_FINITE, (modbus_decode_result_t)99};
  for (size_t i = 0; i < sizeof(rejected) / sizeof(rejected[0]); i++) {
    TEST_ASSERT_EQUAL_MESSAGE(MODBUS_OUTCOME_REFUSED, modbus_health_classify_decode(rejected[i]),
                              modbus_decode_result_name(rejected[i]));
  }
}

/* ------------------------------------------------------------ tracked tags */

static tag_config_t mb_tag(uint8_t slave, uint8_t fc, tag_type_t type, tag_access_t access) {
  tag_config_t t;
  memset(&t, 0, sizeof(t));
  t.source = TAG_SOURCE_MODBUS;
  t.access = access;
  t.dataType = type;
  t.sourceConfig.modbus.slaveId = slave;
  t.sourceConfig.modbus.functionCode = fc;
  t.sourceConfig.modbus.quantity = 1;
  return t;
}

void test_tag_tracked_only_for_reads_that_reach_the_bus(void) {
  tag_config_t t = mb_tag(1, 0x03, TAG_UINT16, TAG_ACCESS_READ_ONLY);
  TEST_ASSERT_TRUE(modbus_health_tag_tracked(&t));
  t.access = TAG_ACCESS_READ_WRITE;
  TEST_ASSERT_TRUE(modbus_health_tag_tracked(&t));
  t.access = TAG_ACCESS_WRITE_ONLY;
  TEST_ASSERT_FALSE(modbus_health_tag_tracked(&t));

  tag_config_t w = mb_tag(1, 0x06, TAG_UINT16, TAG_ACCESS_READ_ONLY);  // refused read
  TEST_ASSERT_FALSE(modbus_health_tag_tracked(&w));
  tag_config_t s = mb_tag(1, 0x03, TAG_STRING, TAG_ACCESS_READ_ONLY);  // cannot decode
  TEST_ASSERT_FALSE(modbus_health_tag_tracked(&s));
  tag_config_t c = mb_tag(1, 0x01, TAG_UINT16, TAG_ACCESS_READ_ONLY);  // numeric from coils
  TEST_ASSERT_FALSE(modbus_health_tag_tracked(&c));
  tag_config_t b = mb_tag(1, 0x01, TAG_BOOL, TAG_ACCESS_READ_ONLY);
  TEST_ASSERT_TRUE(modbus_health_tag_tracked(&b));

  tag_config_t sys = mb_tag(1, 0x03, TAG_UINT16, TAG_ACCESS_READ_ONLY);
  sys.source = TAG_SOURCE_SYSTEM;
  TEST_ASSERT_FALSE(modbus_health_tag_tracked(&sys));
  TEST_ASSERT_FALSE(modbus_health_tag_tracked(NULL));
}

/* ------------------------------------------------------------ state machine */

void test_new_slave_is_up_and_polled(void) {
  TEST_ASSERT_TRUE(modbus_health_add_slave(&h, 2));
  TEST_ASSERT_FALSE(modbus_health_is_down(&h, 2));
  TEST_ASSERT_EQUAL(MODBUS_POLL, modbus_health_decide(&h, 2, 0));
  TEST_ASSERT_EQUAL_UINT32(0, modbus_health_generation(&h));
}

void test_add_same_slave_twice_tracks_it_once(void) {
  TEST_ASSERT_TRUE(modbus_health_add_slave(&h, 2));
  TEST_ASSERT_TRUE(modbus_health_add_slave(&h, 2));
  TEST_ASSERT_EQUAL_UINT8(1, h.count);
}

void test_two_timeouts_then_answer_stays_up(void) {
  modbus_health_add_slave(&h, 2);
  TEST_ASSERT_EQUAL(MODBUS_HEALTH_NO_CHANGE, timeout(2, 100).change);
  TEST_ASSERT_EQUAL(MODBUS_HEALTH_NO_CHANGE, timeout(2, 200).change);
  TEST_ASSERT_EQUAL(MODBUS_HEALTH_NO_CHANGE, answer(2, 300).change);
  // The answer reset the count: two more timeouts are still not enough.
  TEST_ASSERT_EQUAL(MODBUS_HEALTH_NO_CHANGE, timeout(2, 400).change);
  TEST_ASSERT_EQUAL(MODBUS_HEALTH_NO_CHANGE, timeout(2, 500).change);
  TEST_ASSERT_FALSE(modbus_health_is_down(&h, 2));
  TEST_ASSERT_EQUAL_UINT32(0, modbus_health_generation(&h));
}

void test_three_timeouts_take_slave_down(void) {
  modbus_health_add_slave(&h, 2);
  timeout(2, 100);
  timeout(2, 200);
  modbus_health_transition_t t = timeout(2, 300);
  TEST_ASSERT_EQUAL(MODBUS_HEALTH_WENT_DOWN, t.change);
  TEST_ASSERT_EQUAL_UINT8(2, t.slaveId);
  TEST_ASSERT_EQUAL_UINT8(3, t.failCount);
  TEST_ASSERT_EQUAL_HEX8(MODBUS_ERR_TIMEOUT, t.failCode);
  TEST_ASSERT_EQUAL(MODBUS_OUTCOME_NO_REPLY, t.failKind);
  TEST_ASSERT_EQUAL_UINT32(MODBUS_SLAVE_PROBE_FIRST_MS, t.probeMs);
  TEST_ASSERT_TRUE(t.allDown);  // the only slave
  TEST_ASSERT_TRUE(modbus_health_is_down(&h, 2));
  TEST_ASSERT_EQUAL(MODBUS_SKIP, modbus_health_decide(&h, 2, 300));
}

void test_more_failures_while_down_change_nothing(void) {
  modbus_health_add_slave(&h, 2);
  take_down(2, 0);
  const uint32_t gen = modbus_health_generation(&h);
  for (int i = 0; i < 10; i++) {  // backlog of requests queued before the transition
    TEST_ASSERT_EQUAL(MODBUS_HEALTH_NO_CHANGE, timeout(2, 1000u + (uint32_t)i).change);
  }
  TEST_ASSERT_EQUAL_UINT32(gen, modbus_health_generation(&h));
  // The probe period was not stretched by them: first probe still at 10 s.
  TEST_ASSERT_EQUAL(MODBUS_SKIP, modbus_health_decide(&h, 2, 9999));
  TEST_ASSERT_EQUAL(MODBUS_PROBE, modbus_health_decide(&h, 2, 10000));
}

void test_exceptions_never_take_slave_down(void) {
  modbus_health_add_slave(&h, 2);
  for (int i = 0; i < 20; i++) {
    const uint8_t code = (uint8_t)(0x01 + (i % 8));
    TEST_ASSERT_EQUAL(MODBUS_HEALTH_NO_CHANGE,
                      rec(2, modbus_health_classify_error(code), code, (uint32_t)i).change);
  }
  TEST_ASSERT_FALSE(modbus_health_is_down(&h, 2));
}

void test_exception_between_timeouts_resets_count(void) {
  modbus_health_add_slave(&h, 2);
  timeout(2, 0);
  timeout(2, 0);
  rec(2, MODBUS_OUTCOME_REFUSED, MODBUS_ERR_ILLEGAL_DATA_ADDRESS, 0);
  timeout(2, 0);
  TEST_ASSERT_EQUAL(MODBUS_HEALTH_NO_CHANGE, timeout(2, 0).change);
  TEST_ASSERT_FALSE(modbus_health_is_down(&h, 2));
}

void test_crc_errors_take_slave_down_as_bad_replies(void) {
  modbus_health_add_slave(&h, 7);
  rec(7, MODBUS_OUTCOME_BAD_REPLY, MODBUS_ERR_CRC_ERROR, 0);
  rec(7, MODBUS_OUTCOME_BAD_REPLY, MODBUS_ERR_CRC_ERROR, 0);
  modbus_health_transition_t t = rec(7, MODBUS_OUTCOME_BAD_REPLY, MODBUS_ERR_CRC_ERROR, 0);
  TEST_ASSERT_EQUAL(MODBUS_HEALTH_WENT_DOWN, t.change);
  TEST_ASSERT_EQUAL(MODBUS_OUTCOME_BAD_REPLY, t.failKind);
  TEST_ASSERT_EQUAL_HEX8(MODBUS_ERR_CRC_ERROR, t.failCode);
}

void test_mixed_failures_count_together_reason_is_last(void) {
  modbus_health_add_slave(&h, 7);
  rec(7, MODBUS_OUTCOME_BAD_REPLY, MODBUS_ERR_CRC_ERROR, 0);
  rec(7, MODBUS_OUTCOME_BAD_REPLY, MODBUS_ERR_SERVER_ID_MISMATCH, 0);
  modbus_health_transition_t t = timeout(7, 0);
  TEST_ASSERT_EQUAL(MODBUS_HEALTH_WENT_DOWN, t.change);
  TEST_ASSERT_EQUAL(MODBUS_OUTCOME_NO_REPLY, t.failKind);
  TEST_ASSERT_EQUAL_HEX8(MODBUS_ERR_TIMEOUT, t.failCode);
}

void test_local_outcomes_are_ignored(void) {
  modbus_health_add_slave(&h, 2);
  timeout(2, 0);
  timeout(2, 0);
  // Queue full / parameter errors between them: neither a failure nor an answer.
  for (int i = 0; i < 5; i++) {
    TEST_ASSERT_EQUAL(MODBUS_HEALTH_NO_CHANGE,
                      rec(2, MODBUS_OUTCOME_LOCAL, MODBUS_ERR_REQUEST_QUEUE_FULL, 0).change);
  }
  TEST_ASSERT_FALSE(modbus_health_is_down(&h, 2));
  TEST_ASSERT_EQUAL(MODBUS_HEALTH_WENT_DOWN, timeout(2, 0).change);  // streak was kept
  // And while DOWN a local outcome does not bring it up.
  TEST_ASSERT_EQUAL(MODBUS_HEALTH_NO_CHANGE,
                    rec(2, MODBUS_OUTCOME_LOCAL, MODBUS_ERR_REQUEST_QUEUE_FULL, 0).change);
  TEST_ASSERT_TRUE(modbus_health_is_down(&h, 2));
}

void test_answer_brings_down_slave_up(void) {
  modbus_health_add_slave(&h, 2);
  take_down(2, 1000);
  modbus_health_transition_t t = answer(2, 26000);
  TEST_ASSERT_EQUAL(MODBUS_HEALTH_CAME_UP, t.change);
  TEST_ASSERT_EQUAL_UINT32(25000, t.downForMs);
  TEST_ASSERT_FALSE(t.allDown);
  TEST_ASSERT_FALSE(modbus_health_is_down(&h, 2));
  TEST_ASSERT_EQUAL(MODBUS_POLL, modbus_health_decide(&h, 2, 26000));
}

void test_refused_reply_brings_down_slave_up(void) {
  modbus_health_add_slave(&h, 2);
  take_down(2, 0);
  TEST_ASSERT_EQUAL(MODBUS_HEALTH_CAME_UP,
                    rec(2, MODBUS_OUTCOME_REFUSED, MODBUS_ERR_SERVER_DEVICE_BUSY, 5).change);
}

/* ------------------------------------------------------------ probes */

void test_probe_periods_double_up_to_five_minutes(void) {
  modbus_health_add_slave(&h, 2);
  take_down(2, 0);
  const uint32_t expected[] = {10000, 20000, 40000, 80000, 160000, 300000, 300000, 300000};
  uint32_t t = 0;
  for (size_t i = 0; i < sizeof(expected) / sizeof(expected[0]); i++) {
    TEST_ASSERT_EQUAL_MESSAGE(MODBUS_SKIP, modbus_health_decide(&h, 2, t + expected[i] - 1u),
                              "one ms before the probe");
    TEST_ASSERT_EQUAL_MESSAGE(MODBUS_PROBE, modbus_health_decide(&h, 2, t + expected[i]),
                              "probe due");
    t += expected[i];
    timeout(2, t + 2000u);  // the probe times out: still DOWN
    TEST_ASSERT_TRUE(modbus_health_is_down(&h, 2));
  }
}

void test_probe_is_handed_out_once_per_period(void) {
  modbus_health_add_slave(&h, 2);
  take_down(2, 0);
  TEST_ASSERT_EQUAL(MODBUS_PROBE, modbus_health_decide(&h, 2, 10000));
  // Second and third tag of the same slave in the same scan, and later scans.
  TEST_ASSERT_EQUAL(MODBUS_SKIP, modbus_health_decide(&h, 2, 10000));
  TEST_ASSERT_EQUAL(MODBUS_SKIP, modbus_health_decide(&h, 2, 10001));
  TEST_ASSERT_EQUAL(MODBUS_SKIP, modbus_health_decide(&h, 2, 29999));
  TEST_ASSERT_EQUAL(MODBUS_PROBE, modbus_health_decide(&h, 2, 30000));
}

void test_late_probe_counts_its_period_from_when_it_was_sent(void) {
  modbus_health_add_slave(&h, 2);
  take_down(2, 0);
  // Nobody asked until 15 s (slow scan): the probe goes out then.
  TEST_ASSERT_EQUAL(MODBUS_PROBE, modbus_health_decide(&h, 2, 15000));
  TEST_ASSERT_EQUAL(MODBUS_SKIP, modbus_health_decide(&h, 2, 34999));
  TEST_ASSERT_EQUAL(MODBUS_PROBE, modbus_health_decide(&h, 2, 35000));
}

void test_probe_answer_brings_up_and_resets_backoff(void) {
  modbus_health_add_slave(&h, 2);
  take_down(2, 0);
  TEST_ASSERT_EQUAL(MODBUS_PROBE, modbus_health_decide(&h, 2, 10000));
  timeout(2, 12000);
  TEST_ASSERT_EQUAL(MODBUS_PROBE, modbus_health_decide(&h, 2, 30000));
  timeout(2, 32000);
  TEST_ASSERT_EQUAL(MODBUS_PROBE, modbus_health_decide(&h, 2, 70000));  // period now 80 s
  TEST_ASSERT_EQUAL(MODBUS_HEALTH_CAME_UP, answer(2, 70100).change);
  TEST_ASSERT_EQUAL(MODBUS_POLL, modbus_health_decide(&h, 2, 70200));

  // Down again: the first probe is 10 s away, not 80 s.
  take_down(2, 100000);
  TEST_ASSERT_EQUAL(MODBUS_SKIP, modbus_health_decide(&h, 2, 109999));
  TEST_ASSERT_EQUAL(MODBUS_PROBE, modbus_health_decide(&h, 2, 110000));
}

void test_probe_timing_across_millis_wrap(void) {
  modbus_health_add_slave(&h, 2);
  const uint32_t down = UINT32_MAX - 4000u;  // 4 s before the wrap
  take_down(2, down);
  TEST_ASSERT_EQUAL(MODBUS_SKIP, modbus_health_decide(&h, 2, UINT32_MAX));
  TEST_ASSERT_EQUAL(MODBUS_SKIP, modbus_health_decide(&h, 2, 5000u));  // 9001 ms after
  TEST_ASSERT_EQUAL(MODBUS_PROBE, modbus_health_decide(&h, 2, down + 10000u));  // 5999 after the wrap
  TEST_ASSERT_EQUAL(MODBUS_SKIP, modbus_health_decide(&h, 2, down + 29999u));
  TEST_ASSERT_EQUAL(MODBUS_PROBE, modbus_health_decide(&h, 2, down + 30000u));
}

void test_down_duration_across_millis_wrap(void) {
  modbus_health_add_slave(&h, 2);
  take_down(2, UINT32_MAX - 999u);
  TEST_ASSERT_EQUAL_UINT32(3000u, answer(2, 2000u).downForMs);
}

void test_time_before_the_transition_is_out_of_order_not_a_wrap(void) {
  modbus_health_add_slave(&h, 2);
  take_down(2, 50000);
  // The acquisition task read millis() just before the worker's transition.
  TEST_ASSERT_EQUAL(MODBUS_SKIP, modbus_health_decide(&h, 2, 49990));
  TEST_ASSERT_EQUAL(MODBUS_SKIP, modbus_health_decide(&h, 2, 50000u - MODBUS_HEALTH_MAX_SKEW_MS));
  TEST_ASSERT_EQUAL(MODBUS_PROBE, modbus_health_decide(&h, 2, 60000));
  // An answer stamped just before the transition reports 0 ms down, not 49 days.
  modbus_health_transition_t t = answer(2, 49990);
  TEST_ASSERT_EQUAL(MODBUS_HEALTH_CAME_UP, t.change);
  TEST_ASSERT_EQUAL_UINT32(0, t.downForMs);
}

/* ------------------------------------------------------------ generation */

void test_generation_changes_only_on_transitions(void) {
  modbus_health_add_slave(&h, 1);
  modbus_health_add_slave(&h, 2);
  TEST_ASSERT_EQUAL_UINT32(0, modbus_health_generation(&h));
  timeout(1, 0);
  timeout(1, 0);
  answer(2, 0);
  rec(1, MODBUS_OUTCOME_LOCAL, MODBUS_ERR_REQUEST_QUEUE_FULL, 0);
  TEST_ASSERT_EQUAL_UINT32(0, modbus_health_generation(&h));
  timeout(1, 0);  // DOWN
  TEST_ASSERT_EQUAL_UINT32(1, modbus_health_generation(&h));
  timeout(1, 0);
  modbus_health_decide(&h, 1, 10000);  // a probe is not a transition
  TEST_ASSERT_EQUAL_UINT32(1, modbus_health_generation(&h));
  answer(1, 11000);  // UP
  TEST_ASSERT_EQUAL_UINT32(2, modbus_health_generation(&h));
  answer(1, 11000);
  TEST_ASSERT_EQUAL_UINT32(2, modbus_health_generation(&h));
}

void test_generation_wraps(void) {
  modbus_health_add_slave(&h, 1);
  h.generation = UINT32_MAX;
  take_down(1, 0);
  TEST_ASSERT_EQUAL_UINT32(0, modbus_health_generation(&h));
}

/* ------------------------------------------------------------ all down */

void test_all_down_with_one_slave(void) {
  TEST_ASSERT_FALSE(modbus_health_all_down(&h));  // no slaves: never "all down"
  modbus_health_add_slave(&h, 1);
  TEST_ASSERT_FALSE(modbus_health_all_down(&h));
  take_down(1, 0);
  TEST_ASSERT_TRUE(modbus_health_all_down(&h));
  modbus_health_transition_t t = answer(1, 1);
  TEST_ASSERT_FALSE(t.allDown);
  TEST_ASSERT_FALSE(modbus_health_all_down(&h));
}

void test_all_down_with_two_slaves(void) {
  modbus_health_add_slave(&h, 1);
  modbus_health_add_slave(&h, 2);
  take_down(1, 0);
  TEST_ASSERT_FALSE(modbus_health_all_down(&h));  // one dead, one alive: not the bus
  timeout(2, 0);
  timeout(2, 0);
  modbus_health_transition_t t = timeout(2, 0);
  TEST_ASSERT_EQUAL(MODBUS_HEALTH_WENT_DOWN, t.change);
  TEST_ASSERT_TRUE(t.allDown);
  t = answer(2, 1);  // the first one back ends "all down"
  TEST_ASSERT_EQUAL(MODBUS_HEALTH_CAME_UP, t.change);
  TEST_ASSERT_FALSE(t.allDown);
  TEST_ASSERT_TRUE(modbus_health_is_down(&h, 1));
}

void test_all_down_with_full_table(void) {
  for (uint8_t id = 1; id <= MODBUS_HEALTH_MAX_SLAVES; id++) {
    TEST_ASSERT_TRUE(modbus_health_add_slave(&h, id));
  }
  for (uint8_t id = 1; id < MODBUS_HEALTH_MAX_SLAVES; id++) {
    take_down(id, 0);
    TEST_ASSERT_FALSE(modbus_health_all_down(&h));
  }
  take_down(MODBUS_HEALTH_MAX_SLAVES, 0);
  TEST_ASSERT_TRUE(modbus_health_all_down(&h));
}

/* ------------------------------------------------------------ unknown / full */

void test_unknown_slave_is_polled_and_not_recorded(void) {
  modbus_health_add_slave(&h, 1);
  for (int i = 0; i < 5; i++) {
    modbus_health_transition_t t = timeout(9, 0);
    TEST_ASSERT_EQUAL(MODBUS_HEALTH_NO_CHANGE, t.change);
    TEST_ASSERT_EQUAL_UINT8(9, t.slaveId);
  }
  TEST_ASSERT_FALSE(modbus_health_is_down(&h, 9));
  TEST_ASSERT_EQUAL(MODBUS_POLL, modbus_health_decide(&h, 9, 0));
  TEST_ASSERT_EQUAL_UINT8(1, h.count);
  TEST_ASSERT_EQUAL_UINT32(0, modbus_health_generation(&h));
}

void test_table_full_extra_slaves_always_up(void) {
  for (uint8_t id = 1; id <= MODBUS_HEALTH_MAX_SLAVES; id++) modbus_health_add_slave(&h, id);
  TEST_ASSERT_FALSE(modbus_health_add_slave(&h, 200));
  TEST_ASSERT_FALSE(modbus_health_add_slave(&h, 200));  // counted once
  TEST_ASSERT_FALSE(modbus_health_add_slave(&h, 201));
  TEST_ASSERT_EQUAL_UINT16(2, h.untracked);
  TEST_ASSERT_TRUE(modbus_health_add_slave(&h, 5));  // already tracked
  for (int i = 0; i < 5; i++) timeout(200, 0);
  TEST_ASSERT_EQUAL(MODBUS_POLL, modbus_health_decide(&h, 200, 0));
  // Untracked slaves count as UP: the bus is never "all down" then.
  for (uint8_t id = 1; id <= MODBUS_HEALTH_MAX_SLAVES; id++) take_down(id, 0);
  TEST_ASSERT_FALSE(modbus_health_all_down(&h));
}

void test_slave_ids_0_and_255_are_valid_keys(void) {
  TEST_ASSERT_TRUE(modbus_health_add_slave(&h, 0));
  TEST_ASSERT_TRUE(modbus_health_add_slave(&h, 255));
  take_down(255, 0);
  TEST_ASSERT_TRUE(modbus_health_is_down(&h, 255));
  TEST_ASSERT_FALSE(modbus_health_is_down(&h, 0));
}

void test_null_table_is_harmless(void) {
  modbus_health_transition_t t;
  modbus_health_record(NULL, 1, MODBUS_OUTCOME_NO_REPLY, MODBUS_ERR_TIMEOUT, 0, &t);
  TEST_ASSERT_EQUAL(MODBUS_HEALTH_NO_CHANGE, t.change);
  TEST_ASSERT_FALSE(t.allDown);
  modbus_health_record(&h, 1, MODBUS_OUTCOME_NO_REPLY, MODBUS_ERR_TIMEOUT, 0, NULL);
  TEST_ASSERT_EQUAL(MODBUS_POLL, modbus_health_decide(NULL, 1, 0));
  TEST_ASSERT_FALSE(modbus_health_add_slave(NULL, 1));
  TEST_ASSERT_FALSE(modbus_health_is_down(NULL, 1));
  TEST_ASSERT_FALSE(modbus_health_all_down(NULL));
  TEST_ASSERT_EQUAL_UINT32(0, modbus_health_generation(NULL));
  modbus_health_reset(NULL);
}

void test_zeroed_table_is_empty(void) {
  static modbus_health_t z;  // zero-initialised static storage
  TEST_ASSERT_EQUAL(MODBUS_POLL, modbus_health_decide(&z, 0, 0));
  TEST_ASSERT_FALSE(modbus_health_is_down(&z, 0));
  TEST_ASSERT_FALSE(modbus_health_all_down(&z));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_classify_exceptions_01_to_08_are_alive);
  RUN_TEST(test_classify_no_reply_codes);
  RUN_TEST(test_classify_bad_reply_codes);
  RUN_TEST(test_classify_local_codes_say_nothing);
  RUN_TEST(test_classify_every_code_by_range);
  RUN_TEST(test_error_names);
  RUN_TEST(test_classify_decode_results);
  RUN_TEST(test_tag_tracked_only_for_reads_that_reach_the_bus);
  RUN_TEST(test_new_slave_is_up_and_polled);
  RUN_TEST(test_add_same_slave_twice_tracks_it_once);
  RUN_TEST(test_two_timeouts_then_answer_stays_up);
  RUN_TEST(test_three_timeouts_take_slave_down);
  RUN_TEST(test_more_failures_while_down_change_nothing);
  RUN_TEST(test_exceptions_never_take_slave_down);
  RUN_TEST(test_exception_between_timeouts_resets_count);
  RUN_TEST(test_crc_errors_take_slave_down_as_bad_replies);
  RUN_TEST(test_mixed_failures_count_together_reason_is_last);
  RUN_TEST(test_local_outcomes_are_ignored);
  RUN_TEST(test_answer_brings_down_slave_up);
  RUN_TEST(test_refused_reply_brings_down_slave_up);
  RUN_TEST(test_probe_periods_double_up_to_five_minutes);
  RUN_TEST(test_probe_is_handed_out_once_per_period);
  RUN_TEST(test_late_probe_counts_its_period_from_when_it_was_sent);
  RUN_TEST(test_probe_answer_brings_up_and_resets_backoff);
  RUN_TEST(test_probe_timing_across_millis_wrap);
  RUN_TEST(test_down_duration_across_millis_wrap);
  RUN_TEST(test_time_before_the_transition_is_out_of_order_not_a_wrap);
  RUN_TEST(test_generation_changes_only_on_transitions);
  RUN_TEST(test_generation_wraps);
  RUN_TEST(test_all_down_with_one_slave);
  RUN_TEST(test_all_down_with_two_slaves);
  RUN_TEST(test_all_down_with_full_table);
  RUN_TEST(test_unknown_slave_is_polled_and_not_recorded);
  RUN_TEST(test_table_full_extra_slaves_always_up);
  RUN_TEST(test_slave_ids_0_and_255_are_valid_keys);
  RUN_TEST(test_null_table_is_harmless);
  RUN_TEST(test_zeroed_table_is_empty);
  return UNITY_END();
}
