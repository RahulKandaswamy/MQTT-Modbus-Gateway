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

/* Decision for a tag that is always the one next in the probe rotation
 * (tag 1, rotation says tag 1): the pre-rotation behaviour. */
static modbus_poll_t dec(modbus_health_t* hh, uint8_t slave, uint32_t now) {
  return modbus_health_decide(hh, slave, 1u, 1u, now);
}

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
                           MODBUS_ERR_PACKET_LENGTH_ERROR,
                           MODBUS_ERR_TCP_HEAD_MISMATCH, MODBUS_ERR_ASCII_FRAME_ERR,
                           MODBUS_ERR_ASCII_CRC_ERR,     MODBUS_ERR_ASCII_INVALID_CHAR,
                           MODBUS_ERR_UNDEFINED_ERROR};
  for (size_t i = 0; i < sizeof(codes); i++) {
    TEST_ASSERT_EQUAL_MESSAGE(MODBUS_OUTCOME_BAD_REPLY, modbus_health_classify_error(codes[i]),
                              modbus_health_error_name(codes[i]));
  }
}

void test_classify_server_id_mismatch_is_neutral(void) {
  // Another slave's late reply in this request's window: not the asked slave's fault.
  TEST_ASSERT_EQUAL(MODBUS_OUTCOME_NEUTRAL, modbus_health_classify_error(MODBUS_ERR_SERVER_ID_MISMATCH));
  TEST_ASSERT_EQUAL_STRING("SERVER_ID_MISMATCH", modbus_health_error_name(MODBUS_ERR_SERVER_ID_MISMATCH));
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
  TEST_ASSERT_EQUAL(MODBUS_POLL, dec(&h, 2, 0));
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
  TEST_ASSERT_EQUAL(MODBUS_SKIP, dec(&h, 2, 300));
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
  TEST_ASSERT_EQUAL(MODBUS_SKIP, dec(&h, 2, 9999));
  TEST_ASSERT_EQUAL(MODBUS_PROBE, dec(&h, 2, 10000));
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
  rec(7, MODBUS_OUTCOME_BAD_REPLY, MODBUS_ERR_PACKET_LENGTH_ERROR, 0);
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
  TEST_ASSERT_EQUAL(MODBUS_POLL, dec(&h, 2, 26000));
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
    TEST_ASSERT_EQUAL_MESSAGE(MODBUS_SKIP, dec(&h, 2, t + expected[i] - 1u),
                              "one ms before the probe");
    TEST_ASSERT_EQUAL_MESSAGE(MODBUS_PROBE, dec(&h, 2, t + expected[i]),
                              "probe due");
    t += expected[i];
    timeout(2, t + 2000u);  // the probe times out: still DOWN
    TEST_ASSERT_TRUE(modbus_health_is_down(&h, 2));
  }
}

void test_probe_is_handed_out_once_per_period(void) {
  modbus_health_add_slave(&h, 2);
  take_down(2, 0);
  TEST_ASSERT_EQUAL(MODBUS_PROBE, dec(&h, 2, 10000));
  // Second and third tag of the same slave in the same scan, and later scans.
  TEST_ASSERT_EQUAL(MODBUS_SKIP, dec(&h, 2, 10000));
  TEST_ASSERT_EQUAL(MODBUS_SKIP, dec(&h, 2, 10001));
  TEST_ASSERT_EQUAL(MODBUS_SKIP, dec(&h, 2, 29999));
  TEST_ASSERT_EQUAL(MODBUS_PROBE, dec(&h, 2, 30000));
}

void test_late_probe_counts_its_period_from_when_it_was_sent(void) {
  modbus_health_add_slave(&h, 2);
  take_down(2, 0);
  // Nobody asked until 15 s (slow scan): the probe goes out then.
  TEST_ASSERT_EQUAL(MODBUS_PROBE, dec(&h, 2, 15000));
  TEST_ASSERT_EQUAL(MODBUS_SKIP, dec(&h, 2, 34999));
  TEST_ASSERT_EQUAL(MODBUS_PROBE, dec(&h, 2, 35000));
}

void test_probe_answer_brings_up_and_resets_backoff(void) {
  modbus_health_add_slave(&h, 2);
  take_down(2, 0);
  TEST_ASSERT_EQUAL(MODBUS_PROBE, dec(&h, 2, 10000));
  timeout(2, 12000);
  TEST_ASSERT_EQUAL(MODBUS_PROBE, dec(&h, 2, 30000));
  timeout(2, 32000);
  TEST_ASSERT_EQUAL(MODBUS_PROBE, dec(&h, 2, 70000));  // period now 80 s
  TEST_ASSERT_EQUAL(MODBUS_HEALTH_CAME_UP, answer(2, 70100).change);
  TEST_ASSERT_EQUAL(MODBUS_POLL, dec(&h, 2, 70200));

  // Down again: the first probe is 10 s away, not 80 s.
  take_down(2, 100000);
  TEST_ASSERT_EQUAL(MODBUS_SKIP, dec(&h, 2, 109999));
  TEST_ASSERT_EQUAL(MODBUS_PROBE, dec(&h, 2, 110000));
}

void test_probe_timing_across_millis_wrap(void) {
  modbus_health_add_slave(&h, 2);
  const uint32_t down = UINT32_MAX - 4000u;  // 4 s before the wrap
  take_down(2, down);
  TEST_ASSERT_EQUAL(MODBUS_SKIP, dec(&h, 2, UINT32_MAX));
  TEST_ASSERT_EQUAL(MODBUS_SKIP, dec(&h, 2, 5000u));  // 9001 ms after
  TEST_ASSERT_EQUAL(MODBUS_PROBE, dec(&h, 2, down + 10000u));  // 5999 after the wrap
  TEST_ASSERT_EQUAL(MODBUS_SKIP, dec(&h, 2, down + 29999u));
  TEST_ASSERT_EQUAL(MODBUS_PROBE, dec(&h, 2, down + 30000u));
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
  TEST_ASSERT_EQUAL(MODBUS_SKIP, dec(&h, 2, 49990));
  TEST_ASSERT_EQUAL(MODBUS_SKIP, dec(&h, 2, 50000u - MODBUS_HEALTH_MAX_SKEW_MS));
  TEST_ASSERT_EQUAL(MODBUS_PROBE, dec(&h, 2, 60000));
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
  dec(&h, 1, 10000);  // a probe is not a transition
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
  TEST_ASSERT_EQUAL(MODBUS_POLL, dec(&h, 9, 0));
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
  TEST_ASSERT_EQUAL(MODBUS_POLL, dec(&h, 200, 0));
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
  TEST_ASSERT_EQUAL(MODBUS_POLL, dec(NULL, 1, 0));
  TEST_ASSERT_FALSE(modbus_health_add_slave(NULL, 1));
  TEST_ASSERT_FALSE(modbus_health_is_down(NULL, 1));
  TEST_ASSERT_FALSE(modbus_health_all_down(NULL));
  TEST_ASSERT_EQUAL_UINT32(0, modbus_health_generation(NULL));
  modbus_health_reset(NULL);
}

void test_zeroed_table_is_empty(void) {
  static modbus_health_t z;  // zero-initialised static storage
  TEST_ASSERT_EQUAL(MODBUS_POLL, dec(&z, 0, 0));
  TEST_ASSERT_FALSE(modbus_health_is_down(&z, 0));
  TEST_ASSERT_FALSE(modbus_health_all_down(&z));
}

/* ------------------------------------------------------------ item: neutral */

void test_server_id_mismatch_neither_counts_nor_resets(void) {
  modbus_health_add_slave(&h, 2);
  const uint8_t c = MODBUS_ERR_SERVER_ID_MISMATCH;
  timeout(2, 0);
  timeout(2, 0);
  for (int i = 0; i < 5; i++) {
    TEST_ASSERT_EQUAL(MODBUS_HEALTH_NO_CHANGE, rec(2, modbus_health_classify_error(c), c, 0).change);
  }
  TEST_ASSERT_FALSE(modbus_health_is_down(&h, 2));
  TEST_ASSERT_EQUAL(MODBUS_HEALTH_WENT_DOWN, timeout(2, 0).change);  // streak kept
  TEST_ASSERT_EQUAL(MODBUS_HEALTH_NO_CHANGE, rec(2, modbus_health_classify_error(c), c, 1).change);
  TEST_ASSERT_TRUE(modbus_health_is_down(&h, 2));  // does not bring it up either
}

/* ------------------------------------------------------------ untracked tags never probe */

void test_untracked_tag_gets_poll_and_leaves_the_probe(void) {
  modbus_health_add_slave(&h, 2);
  take_down(2, 0);
  tag_config_t str = mb_tag(2, 0x03, TAG_STRING, TAG_ACCESS_READ_ONLY);    // refused read
  str.tagId = 10;
  tag_config_t wfc = mb_tag(2, 0x06, TAG_UINT16, TAG_ACCESS_READ_ONLY);    // write fc as read
  wfc.tagId = 11;
  tag_config_t coil = mb_tag(2, 0x01, TAG_UINT16, TAG_ACCESS_READ_ONLY);   // numeric from coils
  coil.tagId = 12;
  tag_config_t good = mb_tag(2, 0x03, TAG_UINT16, TAG_ACCESS_READ_ONLY);
  good.tagId = 13;
  // They come first in the scan with the probe due: POLL, the probe untouched.
  TEST_ASSERT_EQUAL(MODBUS_POLL, modbus_health_decide_tag(&h, &str, 10, 10000));
  TEST_ASSERT_EQUAL(MODBUS_POLL, modbus_health_decide_tag(&h, &wfc, 11, 10000));
  TEST_ASSERT_EQUAL(MODBUS_POLL, modbus_health_decide_tag(&h, &coil, 12, 10000));
  TEST_ASSERT_TRUE(modbus_health_probe_due(&h, 2, 10000, NULL, NULL));
  TEST_ASSERT_EQUAL(MODBUS_PROBE, modbus_health_decide_tag(&h, &good, 13, 10000));
  TEST_ASSERT_EQUAL(MODBUS_POLL, modbus_health_decide_tag(&h, NULL, 13, 10000));
}

/* ------------------------------------------------------------ probe rotation */

/* Fake registry: slave 2 has tracked tags 21, 22, 23 (registry order 1, 3, 4),
 * an untracked STRING tag (index 2) and a write-only tag (index 5); slave 3
 * has tag 31 (index 0). */
static tag_config_t gReg[6];
static const tag_config_t* reg_at(uint16_t i) { return (i < 6u) ? &gReg[i] : NULL; }

static void reg_setup(void) {
  gReg[0] = mb_tag(3, 0x03, TAG_UINT16, TAG_ACCESS_READ_ONLY); gReg[0].tagId = 31;
  gReg[1] = mb_tag(2, 0x03, TAG_UINT16, TAG_ACCESS_READ_ONLY); gReg[1].tagId = 21;
  gReg[2] = mb_tag(2, 0x03, TAG_STRING, TAG_ACCESS_READ_ONLY); gReg[2].tagId = 29;
  gReg[3] = mb_tag(2, 0x04, TAG_INT16, TAG_ACCESS_READ_WRITE); gReg[3].tagId = 22;
  gReg[4] = mb_tag(2, 0x01, TAG_BOOL, TAG_ACCESS_READ_ONLY);   gReg[4].tagId = 23;
  gReg[5] = mb_tag(2, 0x03, TAG_UINT16, TAG_ACCESS_WRITE_ONLY); gReg[5].tagId = 28;
}

void test_next_probe_tag_rotates_over_tracked_tags(void) {
  reg_setup();
  uint32_t id = 0;
  TEST_ASSERT_TRUE(modbus_health_next_probe_tag(reg_at, 6, 2, false, 0, &id));
  TEST_ASSERT_EQUAL_UINT32(21, id);
  TEST_ASSERT_TRUE(modbus_health_next_probe_tag(reg_at, 6, 2, true, 21, &id));
  TEST_ASSERT_EQUAL_UINT32(22, id);  // skips the STRING tag 29
  TEST_ASSERT_TRUE(modbus_health_next_probe_tag(reg_at, 6, 2, true, 22, &id));
  TEST_ASSERT_EQUAL_UINT32(23, id);
  TEST_ASSERT_TRUE(modbus_health_next_probe_tag(reg_at, 6, 2, true, 23, &id));
  TEST_ASSERT_EQUAL_UINT32(21, id);  // wraps; the write-only 28 is not a candidate
  TEST_ASSERT_TRUE(modbus_health_next_probe_tag(reg_at, 6, 2, true, 99, &id));
  TEST_ASSERT_EQUAL_UINT32(21, id);  // unknown last: the first
  TEST_ASSERT_TRUE(modbus_health_next_probe_tag(reg_at, 6, 3, true, 31, &id));
  TEST_ASSERT_EQUAL_UINT32(31, id);  // a single tag is always next
  id = 7;
  TEST_ASSERT_FALSE(modbus_health_next_probe_tag(reg_at, 6, 9, false, 0, &id));
  TEST_ASSERT_EQUAL_UINT32(7, id);
  TEST_ASSERT_FALSE(modbus_health_next_probe_tag(NULL, 6, 2, false, 0, &id));
  TEST_ASSERT_FALSE(modbus_health_next_probe_tag(reg_at, 6, 2, false, 0, NULL));
  TEST_ASSERT_FALSE(modbus_health_next_probe_tag(reg_at, 0, 2, false, 0, &id));
}

/* One scan of slave 2's tracked tags in registry order, as acquisition asks:
 * returns the tag that got PROBE (0 if none). `skipTag` is not asked
 * (pending). */
static uint32_t scan_slave2(uint32_t now, uint32_t skipTag) {
  static const uint32_t order[] = {21, 22, 23};
  uint32_t probed = 0;
  for (size_t i = 0; i < 3; i++) {
    if (order[i] == skipTag) continue;
    bool hasLast = false;
    uint32_t last = 0, next = order[i];
    if (modbus_health_probe_due(&h, 2, now, &hasLast, &last)) {
      TEST_ASSERT_TRUE(modbus_health_next_probe_tag(reg_at, 6, 2, hasLast, last, &next));
    }
    if (modbus_health_decide(&h, 2, order[i], next, now) == MODBUS_PROBE) {
      TEST_ASSERT_EQUAL_UINT32_MESSAGE(0, probed, "two probes in one scan");
      probed = order[i];
    }
  }
  return probed;
}

void test_probe_rotates_so_one_dead_register_cannot_keep_slave_down(void) {
  reg_setup();
  modbus_health_add_slave(&h, 2);
  take_down(2, 0);
  uint32_t t = 10000, period = 10000;
  const uint32_t expected[] = {21, 22, 23, 21, 22};
  for (size_t i = 0; i < 5; i++) {
    TEST_ASSERT_EQUAL_UINT32(0, scan_slave2(t - 1u, 0));
    TEST_ASSERT_EQUAL_UINT32(expected[i], scan_slave2(t, 0));
    timeout(2, t + 100u);  // that register never answers
    period = (period >= 150000u) ? 300000u : period * 2u;
    t += period;
  }
}

void test_pending_next_tag_lets_another_take_the_probe_after_grace(void) {
  reg_setup();
  modbus_health_add_slave(&h, 2);
  take_down(2, 0);
  // Tag 21 is next but its read is pending (acquisition does not ask).
  TEST_ASSERT_EQUAL_UINT32(0, scan_slave2(10000, 21));
  TEST_ASSERT_EQUAL_UINT32(0, scan_slave2(10000 + MODBUS_SLAVE_PROBE_GRACE_MS - 1u, 21));
  TEST_ASSERT_EQUAL_UINT32(22, scan_slave2(10000 + MODBUS_SLAVE_PROBE_GRACE_MS, 21));
  // The rotation goes on from the tag that took it.
  bool hasLast = false;
  uint32_t last = 0;
  TEST_ASSERT_TRUE(modbus_health_probe_due(&h, 2, 40000, &hasLast, &last));
  TEST_ASSERT_TRUE(hasLast);
  TEST_ASSERT_EQUAL_UINT32(22, last);
}

void test_probe_due_reports_state_without_changing_it(void) {
  modbus_health_add_slave(&h, 2);
  TEST_ASSERT_FALSE(modbus_health_probe_due(&h, 2, 0, NULL, NULL));  // UP
  TEST_ASSERT_FALSE(modbus_health_probe_due(&h, 9, 0, NULL, NULL));  // unknown
  take_down(2, 0);
  TEST_ASSERT_FALSE(modbus_health_probe_due(&h, 2, 9999, NULL, NULL));
  bool hasLast = true;
  uint32_t last = 5;
  TEST_ASSERT_TRUE(modbus_health_probe_due(&h, 2, 10000, &hasLast, &last));
  TEST_ASSERT_FALSE(hasLast);
  TEST_ASSERT_TRUE(modbus_health_probe_due(&h, 2, 10000, NULL, NULL));  // still due
  TEST_ASSERT_FALSE(modbus_health_probe_due(&h, 2, 0u - 5u, NULL, NULL));  // out of order
}

/* ------------------------------------------------------------ probe cancel */

void test_cancelled_probe_is_due_again_with_same_period(void) {
  modbus_health_add_slave(&h, 2);
  take_down(2, 0);
  TEST_ASSERT_EQUAL(MODBUS_PROBE, modbus_health_decide(&h, 2, 21, 21, 10000));
  TEST_ASSERT_FALSE(modbus_health_probe_cancel(&h, 2, 22));  // not the probe's tag
  TEST_ASSERT_TRUE(modbus_health_probe_cancel(&h, 2, 21));
  TEST_ASSERT_FALSE(modbus_health_probe_cancel(&h, 2, 21));  // only once
  // Due again at once, the same tag first (rotation restored), period still 10 s.
  bool hasLast = true;
  uint32_t last = 0;
  TEST_ASSERT_TRUE(modbus_health_probe_due(&h, 2, 10500, &hasLast, &last));
  TEST_ASSERT_FALSE(hasLast);
  TEST_ASSERT_EQUAL(MODBUS_PROBE, modbus_health_decide(&h, 2, 21, 21, 10500));
  // That one reached the bus and failed: the next comes 20 s later, not 40 s.
  timeout(2, 12500);
  TEST_ASSERT_EQUAL(MODBUS_SKIP, modbus_health_decide(&h, 2, 21, 21, 30499));
  TEST_ASSERT_EQUAL(MODBUS_PROBE, modbus_health_decide(&h, 2, 21, 21, 30500));
}

void test_cancel_after_rotation_restores_previous_last_tag(void) {
  modbus_health_add_slave(&h, 2);
  take_down(2, 0);
  TEST_ASSERT_EQUAL(MODBUS_PROBE, modbus_health_decide(&h, 2, 21, 21, 10000));
  TEST_ASSERT_EQUAL(MODBUS_PROBE, modbus_health_decide(&h, 2, 22, 22, 30000));
  TEST_ASSERT_TRUE(modbus_health_probe_cancel(&h, 2, 22));
  bool hasLast = false;
  uint32_t last = 0;
  TEST_ASSERT_TRUE(modbus_health_probe_due(&h, 2, 30000, &hasLast, &last));
  TEST_ASSERT_TRUE(hasLast);
  TEST_ASSERT_EQUAL_UINT32(21, last);  // so 22 is next again
}

void test_cancel_does_nothing_when_up_or_unknown(void) {
  modbus_health_add_slave(&h, 2);
  TEST_ASSERT_FALSE(modbus_health_probe_cancel(&h, 2, 21));  // UP, no probe
  take_down(2, 0);
  TEST_ASSERT_FALSE(modbus_health_probe_cancel(&h, 2, 21));  // no probe handed out
  TEST_ASSERT_EQUAL(MODBUS_PROBE, modbus_health_decide(&h, 2, 21, 21, 10000));
  answer(2, 10100);  // the probe answered: UP
  TEST_ASSERT_FALSE(modbus_health_probe_cancel(&h, 2, 21));
  TEST_ASSERT_FALSE(modbus_health_probe_cancel(&h, 9, 21));
  TEST_ASSERT_FALSE(modbus_health_probe_cancel(NULL, 2, 21));
}

/* ------------------------------------------------------------ per-slave log limit */

void test_log_each_slave_has_its_own_limit(void) {
  modbus_health_add_slave(&h, 1);
  modbus_health_add_slave(&h, 2);
  timeout(1, 0); timeout(1, 0);
  modbus_health_transition_t t1 = timeout(1, 100);
  timeout(2, 0); timeout(2, 0);
  modbus_health_transition_t t2 = timeout(2, 200);  // 100 ms later, other slave
  TEST_ASSERT_TRUE(t1.log);
  TEST_ASSERT_TRUE(t2.log);
  TEST_ASSERT_EQUAL_UINT16(0, t1.notLogged);
  TEST_ASSERT_EQUAL_UINT8(2, t2.slaveId);
}

void test_log_flapping_slave_is_capped_and_ends_on_current_state(void) {
  modbus_health_add_slave(&h, 2);
  take_down(2, 0);                                   // logged
  modbus_health_transition_t t = answer(2, 1000);    // UP within 10 s: not logged
  TEST_ASSERT_EQUAL(MODBUS_HEALTH_CAME_UP, t.change);
  TEST_ASSERT_FALSE(t.log);
  timeout(2, 2000); timeout(2, 2000);
  t = timeout(2, 2000);                              // DOWN again: not logged
  TEST_ASSERT_EQUAL(MODBUS_HEALTH_WENT_DOWN, t.change);
  TEST_ASSERT_FALSE(t.log);

  modbus_health_log_t l;
  TEST_ASSERT_FALSE(modbus_health_take_deferred_log(&h, 9999, &l));  // interval not over
  TEST_ASSERT_TRUE(modbus_health_take_deferred_log(&h, 10000, &l));
  TEST_ASSERT_EQUAL_UINT8(2, l.slaveId);
  TEST_ASSERT_TRUE(l.down);                           // the current state, not "UP"
  TEST_ASSERT_EQUAL_UINT16(2, l.notLogged);
  TEST_ASSERT_EQUAL_HEX8(MODBUS_ERR_TIMEOUT, l.failCode);
  TEST_ASSERT_EQUAL(MODBUS_OUTCOME_NO_REPLY, l.failKind);
  TEST_ASSERT_FALSE(modbus_health_take_deferred_log(&h, 10000, &l));  // taken once

  // The deferred line started a new interval for this slave.
  t = answer(2, 15000);
  TEST_ASSERT_FALSE(t.log);
  t = rec(2, MODBUS_OUTCOME_LOCAL, MODBUS_ERR_REQUEST_QUEUE_FULL, 16000);  // not a change
  TEST_ASSERT_FALSE(t.log);
  timeout(2, 20000); timeout(2, 20000);
  t = timeout(2, 20000);                              // interval over: logged with the count
  TEST_ASSERT_TRUE(t.log);
  TEST_ASSERT_EQUAL_UINT16(1, t.notLogged);
  TEST_ASSERT_FALSE(modbus_health_take_deferred_log(&h, 40000, &l));  // nothing left
}

void test_deferred_log_round_robin(void) {
  modbus_health_add_slave(&h, 1);
  modbus_health_add_slave(&h, 2);
  take_down(1, 0);
  take_down(2, 0);
  answer(1, 100);  // suppressed
  answer(2, 100);  // suppressed
  modbus_health_log_t l;
  TEST_ASSERT_TRUE(modbus_health_take_deferred_log(&h, 10000, &l));
  const uint8_t first = l.slaveId;
  TEST_ASSERT_TRUE(modbus_health_take_deferred_log(&h, 10000, &l));
  TEST_ASSERT_NOT_EQUAL(first, l.slaveId);
  TEST_ASSERT_FALSE(l.down);
  TEST_ASSERT_FALSE(modbus_health_take_deferred_log(&h, 10000, &l));
  TEST_ASSERT_FALSE(modbus_health_take_deferred_log(NULL, 10000, &l));
  TEST_ASSERT_FALSE(modbus_health_take_deferred_log(&h, 10000, NULL));
}

/* ------------------------------------------------------------ bus event */

void test_bus_event_down_once_up_once(void) {
  modbus_bus_event_state_t s;
  memset(&s, 0, sizeof(s));
  TEST_ASSERT_EQUAL(MODBUS_BUS_EVENT_NONE, modbus_bus_event_next(&s, false, 0));  // boot: nothing
  TEST_ASSERT_EQUAL(MODBUS_BUS_EVENT_DOWN, modbus_bus_event_next(&s, true, 100));
  modbus_bus_event_result(&s, MODBUS_BUS_EVENT_DOWN, true, 100);
  TEST_ASSERT_EQUAL(MODBUS_BUS_EVENT_NONE, modbus_bus_event_next(&s, true, 200));
  TEST_ASSERT_EQUAL(MODBUS_BUS_EVENT_UP, modbus_bus_event_next(&s, false, 300));
  modbus_bus_event_result(&s, MODBUS_BUS_EVENT_UP, true, 300);
  TEST_ASSERT_EQUAL(MODBUS_BUS_EVENT_NONE, modbus_bus_event_next(&s, false, 400));
}

void test_bus_event_failed_post_retried_after_wait(void) {
  modbus_bus_event_state_t s;
  memset(&s, 0, sizeof(s));
  TEST_ASSERT_EQUAL(MODBUS_BUS_EVENT_DOWN, modbus_bus_event_next(&s, true, 1000));
  modbus_bus_event_result(&s, MODBUS_BUS_EVENT_DOWN, false, 1000);
  TEST_ASSERT_EQUAL(MODBUS_BUS_EVENT_NONE, modbus_bus_event_next(&s, true, 1000 + MODBUS_BUS_EVENT_RETRY_MS - 1u));
  TEST_ASSERT_EQUAL(MODBUS_BUS_EVENT_NONE, modbus_bus_event_next(&s, true, 990));  // out of order
  TEST_ASSERT_EQUAL(MODBUS_BUS_EVENT_DOWN, modbus_bus_event_next(&s, true, 1000 + MODBUS_BUS_EVENT_RETRY_MS));
  modbus_bus_event_result(&s, MODBUS_BUS_EVENT_DOWN, true, 7000);
  TEST_ASSERT_FALSE(s.retryWait);
  TEST_ASSERT_TRUE(s.downPosted);
}

void test_bus_event_level_back_before_post_posts_nothing(void) {
  modbus_bus_event_state_t s;
  memset(&s, 0, sizeof(s));
  // All down, but back up before the dispatcher's next pass: no DOWN, no UP.
  TEST_ASSERT_EQUAL(MODBUS_BUS_EVENT_NONE, modbus_bus_event_next(&s, false, 0));
  modbus_bus_event_result(&s, MODBUS_BUS_EVENT_NONE, true, 0);  // no-op
  TEST_ASSERT_FALSE(s.downPosted);
  TEST_ASSERT_EQUAL(MODBUS_BUS_EVENT_NONE, modbus_bus_event_next(NULL, true, 0));
  modbus_bus_event_result(NULL, MODBUS_BUS_EVENT_DOWN, true, 0);
}

void test_bus_event_millis_wrap_in_retry(void) {
  modbus_bus_event_state_t s;
  memset(&s, 0, sizeof(s));
  modbus_bus_event_result(&s, MODBUS_BUS_EVENT_DOWN, false, UINT32_MAX - 1000u);
  TEST_ASSERT_EQUAL(MODBUS_BUS_EVENT_NONE, modbus_bus_event_next(&s, true, 2000u));
  TEST_ASSERT_EQUAL(MODBUS_BUS_EVENT_DOWN, modbus_bus_event_next(&s, true, 4000u));
}

/* ------------------------------------------------------------ went-DOWN latch */

static bool bit_set(const uint8_t bits[MODBUS_SLAVE_BITMAP_BYTES], uint8_t id) {
  return (bits[id >> 3] & (uint8_t)(1u << (id & 7u))) != 0u;
}

static unsigned bits_count(const uint8_t bits[MODBUS_SLAVE_BITMAP_BYTES]) {
  unsigned n = 0;
  for (unsigned id = 0; id < 256u; id++) n += bit_set(bits, (uint8_t)id) ? 1u : 0u;
  return n;
}

void test_went_down_latch_empty_at_start(void) {
  modbus_health_add_slave(&h, 1);
  uint8_t bits[MODBUS_SLAVE_BITMAP_BYTES];
  memset(bits, 0, sizeof(bits));
  TEST_ASSERT_FALSE(modbus_health_take_went_down(&h, bits));
  TEST_ASSERT_EQUAL(0u, bits_count(bits));
}

void test_went_down_latch_set_on_went_down(void) {
  modbus_health_add_slave(&h, 7);
  uint8_t bits[MODBUS_SLAVE_BITMAP_BYTES];
  memset(bits, 0, sizeof(bits));
  timeout(7, 0);
  timeout(7, 0);  // two failures: still UP, no latch
  TEST_ASSERT_FALSE(modbus_health_take_went_down(&h, bits));
  modbus_health_transition_t t = timeout(7, 0);  // the third: DOWN
  TEST_ASSERT_EQUAL(MODBUS_HEALTH_WENT_DOWN, t.change);
  TEST_ASSERT_TRUE(modbus_health_take_went_down(&h, bits));
  TEST_ASSERT_TRUE(bit_set(bits, 7));
  TEST_ASSERT_EQUAL(1u, bits_count(bits));
}

void test_went_down_latch_cleared_by_take(void) {
  modbus_health_add_slave(&h, 3);
  take_down(3, 0);
  uint8_t bits[MODBUS_SLAVE_BITMAP_BYTES];
  memset(bits, 0, sizeof(bits));
  TEST_ASSERT_TRUE(modbus_health_take_went_down(&h, bits));
  uint8_t again[MODBUS_SLAVE_BITMAP_BYTES];
  memset(again, 0, sizeof(again));
  TEST_ASSERT_FALSE(modbus_health_take_went_down(&h, again));
  TEST_ASSERT_EQUAL(0u, bits_count(again));
  // Still DOWN: further failures do not set it again (no new transition).
  timeout(3, 100);
  TEST_ASSERT_FALSE(modbus_health_take_went_down(&h, again));
}

void test_went_down_latch_survives_up_in_between(void) {
  modbus_health_add_slave(&h, 9);
  take_down(9, 0);
  modbus_health_transition_t t = answer(9, 25);  // back UP before anyone looked
  TEST_ASSERT_EQUAL(MODBUS_HEALTH_CAME_UP, t.change);
  TEST_ASSERT_FALSE(modbus_health_is_down(&h, 9));
  uint8_t bits[MODBUS_SLAVE_BITMAP_BYTES];
  memset(bits, 0, sizeof(bits));
  TEST_ASSERT_TRUE(modbus_health_take_went_down(&h, bits));
  TEST_ASSERT_TRUE(bit_set(bits, 9));
}

void test_went_down_latch_several_slaves(void) {
  modbus_health_add_slave(&h, 0);
  modbus_health_add_slave(&h, 2);
  modbus_health_add_slave(&h, 8);
  modbus_health_add_slave(&h, 255);
  take_down(0, 0);
  take_down(8, 0);
  take_down(255, 0);
  uint8_t bits[MODBUS_SLAVE_BITMAP_BYTES];
  memset(bits, 0, sizeof(bits));
  TEST_ASSERT_TRUE(modbus_health_take_went_down(&h, bits));
  TEST_ASSERT_TRUE(bit_set(bits, 0));
  TEST_ASSERT_FALSE(bit_set(bits, 2));
  TEST_ASSERT_TRUE(bit_set(bits, 8));
  TEST_ASSERT_TRUE(bit_set(bits, 255));
  TEST_ASSERT_EQUAL(3u, bits_count(bits));
}

void test_went_down_take_ors_into_caller_bits(void) {
  modbus_health_add_slave(&h, 4);
  take_down(4, 0);
  uint8_t bits[MODBUS_SLAVE_BITMAP_BYTES];
  memset(bits, 0, sizeof(bits));
  bits[100 >> 3] |= (uint8_t)(1u << (100 & 7u));  // caller's own, not applied yet
  TEST_ASSERT_TRUE(modbus_health_take_went_down(&h, bits));
  TEST_ASSERT_TRUE(bit_set(bits, 4));
  TEST_ASSERT_TRUE(bit_set(bits, 100));
  TEST_ASSERT_EQUAL(2u, bits_count(bits));
  // Nothing new: false, caller's bits untouched.
  TEST_ASSERT_FALSE(modbus_health_take_went_down(&h, bits));
  TEST_ASSERT_EQUAL(2u, bits_count(bits));
}

void test_went_down_latch_set_again_after_second_transition(void) {
  modbus_health_add_slave(&h, 5);
  uint8_t bits[MODBUS_SLAVE_BITMAP_BYTES];
  take_down(5, 0);
  memset(bits, 0, sizeof(bits));
  TEST_ASSERT_TRUE(modbus_health_take_went_down(&h, bits));
  answer(5, 10);
  take_down(5, 20);
  memset(bits, 0, sizeof(bits));
  TEST_ASSERT_TRUE(modbus_health_take_went_down(&h, bits));
  TEST_ASSERT_TRUE(bit_set(bits, 5));
}

void test_went_down_latch_cleared_by_reset(void) {
  modbus_health_add_slave(&h, 6);
  take_down(6, 0);
  modbus_health_reset(&h);
  uint8_t bits[MODBUS_SLAVE_BITMAP_BYTES];
  memset(bits, 0, sizeof(bits));
  TEST_ASSERT_FALSE(modbus_health_take_went_down(&h, bits));
}

void test_went_down_take_null_is_harmless(void) {
  uint8_t bits[MODBUS_SLAVE_BITMAP_BYTES];
  memset(bits, 0, sizeof(bits));
  TEST_ASSERT_FALSE(modbus_health_take_went_down(NULL, bits));
  TEST_ASSERT_EQUAL(0u, bits_count(bits));
  modbus_health_add_slave(&h, 1);
  take_down(1, 0);
  TEST_ASSERT_FALSE(modbus_health_take_went_down(&h, NULL));
  // The latch is kept when there is nowhere to put it.
  TEST_ASSERT_TRUE(modbus_health_take_went_down(&h, bits));
  TEST_ASSERT_TRUE(bit_set(bits, 1));
}

void test_untracked_slave_never_latched(void) {
  // Untracked slaves are never recorded, so they never go DOWN.
  for (unsigned id = 1; id <= MODBUS_HEALTH_MAX_SLAVES; id++) modbus_health_add_slave(&h, (uint8_t)id);
  TEST_ASSERT_FALSE(modbus_health_add_slave(&h, 200));
  timeout(200, 0);
  timeout(200, 0);
  timeout(200, 0);
  uint8_t bits[MODBUS_SLAVE_BITMAP_BYTES];
  memset(bits, 0, sizeof(bits));
  TEST_ASSERT_FALSE(modbus_health_take_went_down(&h, bits));
}

/* ------------------------------------------------------------ is_tracked */

void test_is_tracked(void) {
  TEST_ASSERT_FALSE(modbus_health_is_tracked(&h, 1));
  modbus_health_add_slave(&h, 1);
  TEST_ASSERT_TRUE(modbus_health_is_tracked(&h, 1));
  TEST_ASSERT_FALSE(modbus_health_is_tracked(&h, 2));
  TEST_ASSERT_FALSE(modbus_health_is_tracked(NULL, 1));
  take_down(1, 0);
  TEST_ASSERT_TRUE(modbus_health_is_tracked(&h, 1));  // DOWN is still tracked
}

void test_is_tracked_false_beyond_table(void) {
  for (unsigned id = 1; id <= MODBUS_HEALTH_MAX_SLAVES; id++) modbus_health_add_slave(&h, (uint8_t)id);
  TEST_ASSERT_TRUE(modbus_health_is_tracked(&h, (uint8_t)MODBUS_HEALTH_MAX_SLAVES));
  TEST_ASSERT_FALSE(modbus_health_add_slave(&h, 100));
  TEST_ASSERT_FALSE(modbus_health_is_tracked(&h, 100));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_went_down_latch_empty_at_start);
  RUN_TEST(test_went_down_latch_set_on_went_down);
  RUN_TEST(test_went_down_latch_cleared_by_take);
  RUN_TEST(test_went_down_latch_survives_up_in_between);
  RUN_TEST(test_went_down_latch_several_slaves);
  RUN_TEST(test_went_down_take_ors_into_caller_bits);
  RUN_TEST(test_went_down_latch_set_again_after_second_transition);
  RUN_TEST(test_went_down_latch_cleared_by_reset);
  RUN_TEST(test_went_down_take_null_is_harmless);
  RUN_TEST(test_untracked_slave_never_latched);
  RUN_TEST(test_is_tracked);
  RUN_TEST(test_is_tracked_false_beyond_table);
  RUN_TEST(test_classify_server_id_mismatch_is_neutral);
  RUN_TEST(test_server_id_mismatch_neither_counts_nor_resets);
  RUN_TEST(test_untracked_tag_gets_poll_and_leaves_the_probe);
  RUN_TEST(test_next_probe_tag_rotates_over_tracked_tags);
  RUN_TEST(test_probe_rotates_so_one_dead_register_cannot_keep_slave_down);
  RUN_TEST(test_pending_next_tag_lets_another_take_the_probe_after_grace);
  RUN_TEST(test_probe_due_reports_state_without_changing_it);
  RUN_TEST(test_cancelled_probe_is_due_again_with_same_period);
  RUN_TEST(test_cancel_after_rotation_restores_previous_last_tag);
  RUN_TEST(test_cancel_does_nothing_when_up_or_unknown);
  RUN_TEST(test_log_each_slave_has_its_own_limit);
  RUN_TEST(test_log_flapping_slave_is_capped_and_ends_on_current_state);
  RUN_TEST(test_deferred_log_round_robin);
  RUN_TEST(test_bus_event_down_once_up_once);
  RUN_TEST(test_bus_event_failed_post_retried_after_wait);
  RUN_TEST(test_bus_event_level_back_before_post_posts_nothing);
  RUN_TEST(test_bus_event_millis_wrap_in_retry);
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
