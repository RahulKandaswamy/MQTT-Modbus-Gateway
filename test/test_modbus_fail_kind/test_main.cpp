// Host-side unit tests for the temporary / final kind of a failed Modbus read
// (ISS-048): a temporary failure keeps the tag's last good value, a final one
// invalidates it at once. The table is in modbus_health.h.
// Run with:  pio test -e native -f test_modbus_fail_kind

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unity.h>

#include "modbus_health.h"

void setUp(void) {}
void tearDown(void) {}

/* The documented table, written out independently of the implementation:
 * true = temporary. Every code 0x00..0xFF is checked against it. */
static bool expected_temporary(uint8_t code) {
  switch (code) {
    // The slave says "try later".
    case MODBUS_ERR_ACKNOWLEDGE:
    case MODBUS_ERR_SERVER_DEVICE_BUSY:
    // No answer.
    case MODBUS_ERR_GATEWAY_PATH_UNAVAIL:
    case MODBUS_ERR_GATEWAY_TARGET_NO_RESP:
    case MODBUS_ERR_TIMEOUT:
    case MODBUS_ERR_IP_CONNECTION_FAILED:
    // Something arrived, not usable.
    case MODBUS_ERR_CRC_ERROR:
    case MODBUS_ERR_FC_MISMATCH:
    case MODBUS_ERR_PACKET_LENGTH_ERROR:
    case MODBUS_ERR_TCP_HEAD_MISMATCH:
    case MODBUS_ERR_ASCII_FRAME_ERR:
    case MODBUS_ERR_ASCII_CRC_ERR:
    case MODBUS_ERR_ASCII_INVALID_CHAR:
    // Another slave's reply.
    case MODBUS_ERR_SERVER_ID_MISMATCH:
    // Local, passes.
    case MODBUS_ERR_REQUEST_QUEUE_FULL:
      return true;
    default:
      return false;
  }
}

/* ------------------------------------------------------------ error codes */

void test_every_error_code_maps_as_documented(void) {
  for (unsigned c = 0; c <= 0xFFu; c++) {
    char msg[48];
    snprintf(msg, sizeof(msg), "code %02X (%s)", c, modbus_health_error_name((uint8_t)c));
    TEST_ASSERT_EQUAL_MESSAGE(expected_temporary((uint8_t)c),
                              modbus_fail_is_temporary_error((uint8_t)c), msg);
  }
}

void test_no_answer_errors_are_temporary(void) {
  TEST_ASSERT_TRUE(modbus_fail_is_temporary_error(MODBUS_ERR_TIMEOUT));
  TEST_ASSERT_TRUE(modbus_fail_is_temporary_error(MODBUS_ERR_CRC_ERROR));
  TEST_ASSERT_TRUE(modbus_fail_is_temporary_error(MODBUS_ERR_PACKET_LENGTH_ERROR));
  TEST_ASSERT_TRUE(modbus_fail_is_temporary_error(MODBUS_ERR_FC_MISMATCH));
  TEST_ASSERT_TRUE(modbus_fail_is_temporary_error(MODBUS_ERR_GATEWAY_PATH_UNAVAIL));
  TEST_ASSERT_TRUE(modbus_fail_is_temporary_error(MODBUS_ERR_GATEWAY_TARGET_NO_RESP));
}

void test_server_id_mismatch_is_temporary(void) {
  TEST_ASSERT_TRUE(modbus_fail_is_temporary_error(MODBUS_ERR_SERVER_ID_MISMATCH));
}

void test_queue_full_is_temporary(void) {
  TEST_ASSERT_TRUE(modbus_fail_is_temporary_error(MODBUS_ERR_REQUEST_QUEUE_FULL));
}

void test_busy_and_acknowledge_exceptions_are_temporary(void) {
  TEST_ASSERT_TRUE(modbus_fail_is_temporary_error(MODBUS_ERR_ACKNOWLEDGE));
  TEST_ASSERT_TRUE(modbus_fail_is_temporary_error(MODBUS_ERR_SERVER_DEVICE_BUSY));
}

void test_refusing_exceptions_are_final(void) {
  TEST_ASSERT_FALSE(modbus_fail_is_temporary_error(MODBUS_ERR_ILLEGAL_FUNCTION));
  TEST_ASSERT_FALSE(modbus_fail_is_temporary_error(MODBUS_ERR_ILLEGAL_DATA_ADDRESS));
  TEST_ASSERT_FALSE(modbus_fail_is_temporary_error(MODBUS_ERR_ILLEGAL_DATA_VALUE));
  TEST_ASSERT_FALSE(modbus_fail_is_temporary_error(MODBUS_ERR_SERVER_DEVICE_FAILURE));
  TEST_ASSERT_FALSE(modbus_fail_is_temporary_error(MODBUS_ERR_NEGATIVE_ACKNOWLEDGE));
  TEST_ASSERT_FALSE(modbus_fail_is_temporary_error(MODBUS_ERR_MEMORY_PARITY_ERROR));
  // Non-standard exception codes (below 0xE0) and 0x09.
  TEST_ASSERT_FALSE(modbus_fail_is_temporary_error(0x09u));
  TEST_ASSERT_FALSE(modbus_fail_is_temporary_error(0x0Cu));
  TEST_ASSERT_FALSE(modbus_fail_is_temporary_error(0xDFu));
}

void test_request_refused_by_library_is_final(void) {
  // addRequest() refuses these for the request itself (slave id, quantity,
  // function code): the next scan sends the same request again.
  TEST_ASSERT_FALSE(modbus_fail_is_temporary_error(MODBUS_ERR_INVALID_SERVER));
  TEST_ASSERT_FALSE(modbus_fail_is_temporary_error(MODBUS_ERR_PARAMETER_COUNT_ERROR));
  TEST_ASSERT_FALSE(modbus_fail_is_temporary_error(MODBUS_ERR_PARAMETER_LIMIT_ERROR));
  TEST_ASSERT_FALSE(modbus_fail_is_temporary_error(MODBUS_ERR_ILLEGAL_IP_OR_PORT));
  TEST_ASSERT_FALSE(modbus_fail_is_temporary_error(MODBUS_ERR_EMPTY_MESSAGE));
  TEST_ASSERT_FALSE(modbus_fail_is_temporary_error(MODBUS_ERR_BROADCAST_ERROR));
  TEST_ASSERT_FALSE(modbus_fail_is_temporary_error(MODBUS_ERR_SUCCESS));
}

void test_unknown_library_errors_are_final(void) {
  TEST_ASSERT_FALSE(modbus_fail_is_temporary_error(MODBUS_ERR_UNDEFINED_ERROR));
  for (unsigned c = 0xF1u; c <= 0xFEu; c++) {
    TEST_ASSERT_FALSE(modbus_fail_is_temporary_error((uint8_t)c));
  }
}

/* The health classification and the fail kind agree: no answer and a reply
 * from another slave are temporary; a refusal is final except "try later";
 * a local error is final except a full queue; unknown codes are final. */
void test_error_kind_consistent_with_health_classification(void) {
  for (unsigned c = 0; c <= 0xFFu; c++) {
    const uint8_t code = (uint8_t)c;
    const bool temporary = modbus_fail_is_temporary_error(code);
    const bool known = strcmp(modbus_health_error_name(code), "UNKNOWN") != 0 &&
                       code != MODBUS_ERR_UNDEFINED_ERROR;
    char msg[48];
    snprintf(msg, sizeof(msg), "code %02X (%s)", c, modbus_health_error_name(code));
    switch (modbus_health_classify_error(code)) {
      case MODBUS_OUTCOME_NO_REPLY:
      case MODBUS_OUTCOME_NEUTRAL:
        TEST_ASSERT_TRUE_MESSAGE(temporary, msg);
        break;
      case MODBUS_OUTCOME_BAD_REPLY:
        TEST_ASSERT_EQUAL_MESSAGE(known, temporary, msg);
        break;
      case MODBUS_OUTCOME_REFUSED:
        TEST_ASSERT_EQUAL_MESSAGE(code == MODBUS_ERR_ACKNOWLEDGE || code == MODBUS_ERR_SERVER_DEVICE_BUSY,
                                  temporary, msg);
        break;
      case MODBUS_OUTCOME_LOCAL:
        TEST_ASSERT_EQUAL_MESSAGE(code == MODBUS_ERR_REQUEST_QUEUE_FULL, temporary, msg);
        break;
      case MODBUS_OUTCOME_ANSWER:
      default:
        TEST_FAIL_MESSAGE(msg);  // an error code is never an answer
    }
  }
}

/* ------------------------------------------------------------ decode results */

void test_every_decode_failure_is_final(void) {
  const modbus_decode_result_t all[] = {
      MODBUS_DECODE_EXCEPTION, MODBUS_DECODE_BAD_FC,    MODBUS_DECODE_BAD_QUANTITY,
      MODBUS_DECODE_BAD_TYPE,  MODBUS_DECODE_BAD_ORDER, MODBUS_DECODE_SHORT,
      MODBUS_DECODE_LONG,      MODBUS_DECODE_BYTECOUNT, MODBUS_DECODE_BAD_PARAM,
      MODBUS_DECODE_NOT_FINITE};
  for (size_t i = 0; i < sizeof(all) / sizeof(all[0]); i++) {
    TEST_ASSERT_FALSE_MESSAGE(modbus_fail_is_temporary_decode(all[i]),
                              modbus_decode_result_name(all[i]));
    // Every decode failure is a reply that arrived: the slave is alive.
    TEST_ASSERT_EQUAL(MODBUS_OUTCOME_REFUSED, modbus_health_classify_decode(all[i]));
  }
}

void test_decode_success_is_not_temporary(void) {
  // Not failures at all; nothing is posted as a failure for them.
  TEST_ASSERT_FALSE(modbus_fail_is_temporary_decode(MODBUS_DECODE_OK));
  TEST_ASSERT_FALSE(modbus_fail_is_temporary_decode(MODBUS_DECODE_WRITE_ECHO));
}

void test_unknown_decode_result_is_final(void) {
  TEST_ASSERT_FALSE(modbus_fail_is_temporary_decode((modbus_decode_result_t)99));
  TEST_ASSERT_FALSE(modbus_fail_is_temporary_decode((modbus_decode_result_t)-1));
}

/* ------------------------------------------------------------ local causes */

void test_lock_timeout_is_temporary(void) {
  TEST_ASSERT_TRUE(modbus_fail_is_temporary_local(MODBUS_LOCAL_LOCK_TIMEOUT));
}

void test_unlock_failure_after_queued_request_is_temporary(void) {
  TEST_ASSERT_TRUE(modbus_fail_is_temporary_local(MODBUS_LOCAL_UNLOCK_FAILED));
}

void test_not_initialised_is_final(void) {
  TEST_ASSERT_FALSE(modbus_fail_is_temporary_local(MODBUS_LOCAL_NOT_INITIALISED));
}

void test_bad_request_is_final(void) {
  TEST_ASSERT_FALSE(modbus_fail_is_temporary_local(MODBUS_LOCAL_BAD_REQUEST));
}

void test_read_refused_by_config_is_final(void) {
  TEST_ASSERT_FALSE(modbus_fail_is_temporary_local(MODBUS_LOCAL_READ_REFUSED));
}

void test_unknown_local_cause_is_final(void) {
  TEST_ASSERT_FALSE(modbus_fail_is_temporary_local((modbus_local_cause_t)99));
}

/* The zero value of a cause is a final one, like the zero value of the
 * response's kind (PROTOCOL_FAIL_FINAL == 0, static_assert in
 * protocol_dispatcher.h; that header needs Arduino and is not host-built). */
void test_zero_local_cause_is_final(void) {
  modbus_local_cause_t c;
  memset(&c, 0, sizeof(c));
  TEST_ASSERT_FALSE(modbus_fail_is_temporary_local(c));
}

/* ------------------------------------------------------------ untracked slaves
 * A slave beyond the health table never goes DOWN, so nothing but the max age
 * would bound a held value: every failure of its tags is final. */

static modbus_health_t h;

static tag_config_t mb_tag(uint8_t slave) {
  tag_config_t t;
  memset(&t, 0, sizeof(t));
  t.source = TAG_SOURCE_MODBUS;
  t.access = TAG_ACCESS_READ_ONLY;
  t.dataType = TAG_UINT16;
  t.sourceConfig.modbus.slaveId = slave;
  t.sourceConfig.modbus.functionCode = 0x03;
  t.sourceConfig.modbus.quantity = 1;
  return t;
}

static void fill_table(void) {
  modbus_health_reset(&h);
  for (unsigned id = 1; id <= MODBUS_HEALTH_MAX_SLAVES; id++) {
    TEST_ASSERT_TRUE(modbus_health_add_slave(&h, (uint8_t)id));
  }
}

void test_tracked_slave_keeps_temporary(void) {
  fill_table();
  tag_config_t t = mb_tag(1);
  TEST_ASSERT_TRUE(modbus_health_fail_temporary(&h, &t, true));
  TEST_ASSERT_FALSE(modbus_health_fail_temporary(&h, &t, false));
}

void test_tracked_down_slave_keeps_temporary(void) {
  // DOWN is handled by the sweep; the kind does not change.
  fill_table();
  tag_config_t t = mb_tag(2);
  for (unsigned i = 0; i < MODBUS_SLAVE_DOWN_AFTER; i++) {
    modbus_health_record(&h, 2, MODBUS_OUTCOME_NO_REPLY, MODBUS_ERR_TIMEOUT, 0, NULL);
  }
  TEST_ASSERT_TRUE(modbus_health_is_down(&h, 2));
  TEST_ASSERT_TRUE(modbus_health_fail_temporary(&h, &t, true));
}

void test_untracked_slave_makes_every_failure_final(void) {
  fill_table();
  TEST_ASSERT_FALSE(modbus_health_add_slave(&h, 100));  // table full
  tag_config_t t = mb_tag(100);
  TEST_ASSERT_FALSE(modbus_health_fail_temporary(&h, &t, true));
  TEST_ASSERT_FALSE(modbus_health_fail_temporary(&h, &t, false));
  // With the error table: a timeout of an untracked slave is final.
  TEST_ASSERT_FALSE(modbus_health_fail_temporary(&h, &t, modbus_fail_is_temporary_error(MODBUS_ERR_TIMEOUT)));
  TEST_ASSERT_FALSE(modbus_health_fail_temporary(
      &h, &t, modbus_fail_is_temporary_error(MODBUS_ERR_REQUEST_QUEUE_FULL)));
  TEST_ASSERT_FALSE(modbus_health_fail_temporary(
      &h, &t, modbus_fail_is_temporary_local(MODBUS_LOCAL_LOCK_TIMEOUT)));
}

void test_slave_never_added_is_final(void) {
  // Empty table (Modbus init failed or not run): nothing is tracked.
  modbus_health_reset(&h);
  tag_config_t t = mb_tag(1);
  TEST_ASSERT_FALSE(modbus_health_fail_temporary(&h, &t, true));
}

void test_fail_temporary_null_or_not_modbus_is_final(void) {
  fill_table();
  tag_config_t t = mb_tag(1);
  TEST_ASSERT_FALSE(modbus_health_fail_temporary(NULL, &t, true));
  TEST_ASSERT_FALSE(modbus_health_fail_temporary(&h, NULL, true));
  t.source = TAG_SOURCE_SYSTEM;
  TEST_ASSERT_FALSE(modbus_health_fail_temporary(&h, &t, true));
}

void test_fail_temporary_follows_slave_not_tag_tracking(void) {
  // A write-only tag of a tracked slave (its own token: a failed write) keeps
  // the kind: the slave can still go DOWN.
  fill_table();
  tag_config_t t = mb_tag(3);
  t.access = TAG_ACCESS_WRITE_ONLY;
  t.sourceConfig.modbus.functionCode = 0x06;
  TEST_ASSERT_TRUE(modbus_health_fail_temporary(&h, &t, true));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_tracked_slave_keeps_temporary);
  RUN_TEST(test_tracked_down_slave_keeps_temporary);
  RUN_TEST(test_untracked_slave_makes_every_failure_final);
  RUN_TEST(test_slave_never_added_is_final);
  RUN_TEST(test_fail_temporary_null_or_not_modbus_is_final);
  RUN_TEST(test_fail_temporary_follows_slave_not_tag_tracking);
  RUN_TEST(test_every_error_code_maps_as_documented);
  RUN_TEST(test_no_answer_errors_are_temporary);
  RUN_TEST(test_server_id_mismatch_is_temporary);
  RUN_TEST(test_queue_full_is_temporary);
  RUN_TEST(test_busy_and_acknowledge_exceptions_are_temporary);
  RUN_TEST(test_refusing_exceptions_are_final);
  RUN_TEST(test_request_refused_by_library_is_final);
  RUN_TEST(test_unknown_library_errors_are_final);
  RUN_TEST(test_error_kind_consistent_with_health_classification);
  RUN_TEST(test_every_decode_failure_is_final);
  RUN_TEST(test_decode_success_is_not_temporary);
  RUN_TEST(test_unknown_decode_result_is_final);
  RUN_TEST(test_lock_timeout_is_temporary);
  RUN_TEST(test_unlock_failure_after_queued_request_is_temporary);
  RUN_TEST(test_not_initialised_is_final);
  RUN_TEST(test_bad_request_is_final);
  RUN_TEST(test_read_refused_by_config_is_final);
  RUN_TEST(test_unknown_local_cause_is_final);
  RUN_TEST(test_zero_local_cause_is_final);
  return UNITY_END();
}
