// Host-side unit tests for the eModbus request tokens and the reply routing
// (ISS-009): read and write replies are told apart by the top bit of the
// token, a write reply never reaches acquisition, and write result lines have
// their own per-tag limit.
// Run with:  pio test -e native -f test_modbus_token

#include <stdint.h>
#include <unity.h>

#include "modbus_token.h"

void setUp(void) {}
void tearDown(void) {}

/* ------------------------------------------------------------ tokens */

void test_token_read_is_tag_id(void) {
  uint32_t t = 0xDEADBEEFu;
  TEST_ASSERT_TRUE(modbus_token_encode(42u, false, &t));
  TEST_ASSERT_EQUAL_HEX32(42u, t);
  TEST_ASSERT_FALSE(modbus_token_is_write(t));
  TEST_ASSERT_EQUAL_UINT32(42u, modbus_token_tag_id(t));
}

void test_token_write_sets_top_bit(void) {
  uint32_t t = 0;
  TEST_ASSERT_TRUE(modbus_token_encode(42u, true, &t));
  TEST_ASSERT_EQUAL_HEX32(0x8000002Au, t);
  TEST_ASSERT_TRUE(modbus_token_is_write(t));
  TEST_ASSERT_EQUAL_UINT32(42u, modbus_token_tag_id(t));
}

void test_token_round_trip_boundaries(void) {
  const uint32_t ids[] = {0u, 1u, 0x7FFFu, 0xFFFFu, 0x10000u, 0x40000000u, TAG_ID_MAX - 1u,
                          TAG_ID_MAX};
  for (unsigned i = 0; i < sizeof(ids) / sizeof(ids[0]); i++) {
    for (int w = 0; w < 2; w++) {
      uint32_t t = 0;
      TEST_ASSERT_TRUE(modbus_token_encode(ids[i], w != 0, &t));
      TEST_ASSERT_EQUAL_UINT32(ids[i], modbus_token_tag_id(t));
      TEST_ASSERT_EQUAL(w != 0, modbus_token_is_write(t));
    }
  }
}

void test_token_max_tag_id(void) {
  uint32_t t = 0;
  TEST_ASSERT_TRUE(modbus_token_encode(TAG_ID_MAX, false, &t));
  TEST_ASSERT_EQUAL_HEX32(0x7FFFFFFFu, t);
  TEST_ASSERT_TRUE(modbus_token_encode(TAG_ID_MAX, true, &t));
  TEST_ASSERT_EQUAL_HEX32(0xFFFFFFFFu, t);
}

void test_token_refuses_tag_id_over_max(void) {
  uint32_t t = 7u;
  TEST_ASSERT_FALSE(modbus_token_encode(TAG_ID_MAX + 1u, false, &t));
  TEST_ASSERT_FALSE(modbus_token_encode(TAG_ID_MAX + 1u, true, &t));
  TEST_ASSERT_FALSE(modbus_token_encode(0xFFFFFFFFu, false, &t));
  TEST_ASSERT_EQUAL_UINT32(7u, t);  // not written
}

void test_token_null_out_refused(void) {
  TEST_ASSERT_FALSE(modbus_token_encode(1u, false, NULL));
  TEST_ASSERT_FALSE(modbus_token_encode(1u, true, NULL));
}

void test_token_write_bit_detection(void) {
  TEST_ASSERT_FALSE(modbus_token_is_write(0u));
  TEST_ASSERT_FALSE(modbus_token_is_write(0x7FFFFFFFu));
  TEST_ASSERT_TRUE(modbus_token_is_write(0x80000000u));
  TEST_ASSERT_TRUE(modbus_token_is_write(0xFFFFFFFFu));
  TEST_ASSERT_EQUAL_UINT32(0u, modbus_token_tag_id(0x80000000u));
  TEST_ASSERT_EQUAL_UINT32(0x7FFFFFFFu, modbus_token_tag_id(0xFFFFFFFFu));
}

void test_token_read_and_write_differ_for_same_tag(void) {
  uint32_t r = 0, w = 0;
  TEST_ASSERT_TRUE(modbus_token_encode(5u, false, &r));
  TEST_ASSERT_TRUE(modbus_token_encode(5u, true, &w));
  TEST_ASSERT_NOT_EQUAL(r, w);
  TEST_ASSERT_EQUAL_UINT32(modbus_token_tag_id(r), modbus_token_tag_id(w));
}

/* ------------------------------------------------------------ routing */

static const modbus_decode_result_t kAllResults[] = {
    MODBUS_DECODE_OK,        MODBUS_DECODE_WRITE_ECHO,   MODBUS_DECODE_EXCEPTION,
    MODBUS_DECODE_BAD_FC,    MODBUS_DECODE_BAD_QUANTITY, MODBUS_DECODE_BAD_TYPE,
    MODBUS_DECODE_BAD_ORDER, MODBUS_DECODE_SHORT,        MODBUS_DECODE_LONG,
    MODBUS_DECODE_BYTECOUNT, MODBUS_DECODE_BAD_PARAM,    MODBUS_DECODE_NOT_FINITE,
    (modbus_decode_result_t)99};

void test_route_read_value_posts_value(void) {
  TEST_ASSERT_EQUAL(MODBUS_REPLY_POST_VALUE, modbus_reply_route_data(false, MODBUS_DECODE_OK));
}

void test_route_read_non_ok_posts_failure(void) {
  for (unsigned i = 0; i < sizeof(kAllResults) / sizeof(kAllResults[0]); i++) {
    if (kAllResults[i] == MODBUS_DECODE_OK) continue;
    TEST_ASSERT_EQUAL_MESSAGE(MODBUS_REPLY_POST_FAILURE, modbus_reply_route_data(false, kAllResults[i]),
                              modbus_decode_result_name(kAllResults[i]));
  }
}

void test_route_write_echo_for_read_token_is_failure(void) {
  // A read never expects an echo: a failure, never a value and never "confirmed".
  TEST_ASSERT_EQUAL(MODBUS_REPLY_POST_FAILURE,
                    modbus_reply_route_data(false, MODBUS_DECODE_WRITE_ECHO));
}

void test_route_write_echo_confirms(void) {
  TEST_ASSERT_EQUAL(MODBUS_REPLY_WRITE_CONFIRMED,
                    modbus_reply_route_data(true, MODBUS_DECODE_WRITE_ECHO));
}

void test_route_write_non_echo_fails_and_never_posts(void) {
  for (unsigned i = 0; i < sizeof(kAllResults) / sizeof(kAllResults[0]); i++) {
    if (kAllResults[i] == MODBUS_DECODE_WRITE_ECHO) continue;
    const modbus_reply_route_t r = modbus_reply_route_data(true, kAllResults[i]);
    TEST_ASSERT_EQUAL_MESSAGE(MODBUS_REPLY_WRITE_FAILED, r,
                              modbus_decode_result_name(kAllResults[i]));
    TEST_ASSERT_FALSE(modbus_reply_route_posts(r));
  }
}

void test_route_write_read_shaped_reply_posts_no_value(void) {
  // A read-shaped reply to a write token that decodes as a value is no confirmation.
  TEST_ASSERT_EQUAL(MODBUS_REPLY_WRITE_FAILED, modbus_reply_route_data(true, MODBUS_DECODE_OK));
}

void test_route_error_by_operation(void) {
  TEST_ASSERT_EQUAL(MODBUS_REPLY_POST_FAILURE, modbus_reply_route_error(false));
  TEST_ASSERT_EQUAL(MODBUS_REPLY_WRITE_FAILED, modbus_reply_route_error(true));
  TEST_ASSERT_TRUE(modbus_reply_route_posts(modbus_reply_route_error(false)));
  TEST_ASSERT_FALSE(modbus_reply_route_posts(modbus_reply_route_error(true)));
}

void test_route_posts_only_for_read_routes(void) {
  TEST_ASSERT_TRUE(modbus_reply_route_posts(MODBUS_REPLY_POST_VALUE));
  TEST_ASSERT_TRUE(modbus_reply_route_posts(MODBUS_REPLY_POST_FAILURE));
  TEST_ASSERT_FALSE(modbus_reply_route_posts(MODBUS_REPLY_WRITE_CONFIRMED));
  TEST_ASSERT_FALSE(modbus_reply_route_posts(MODBUS_REPLY_WRITE_FAILED));
  TEST_ASSERT_FALSE(modbus_reply_route_posts((modbus_reply_route_t)42));
}

/* Exception 03 refusing an FC06 write, as eModbus 1.7.6 would deliver it in
 * onData if it ever did (normally onError): decoded with the tag's fc, routed
 * as a failed write, nothing posted. */
void test_route_write_exception_frame(void) {
  const uint8_t frame[] = {0x01, 0x86, 0x03};
  tag_value_t v;
  const modbus_decode_result_t res =
      modbus_decode_read(frame, sizeof(frame), 0x06, 1, TAG_UINT16, WORD_ABCD, &v);
  TEST_ASSERT_EQUAL(MODBUS_DECODE_EXCEPTION, res);
  TEST_ASSERT_EQUAL(MODBUS_REPLY_WRITE_FAILED, modbus_reply_route_data(true, res));
}

/* A slave answering an FC06 write with another fc (garbage or a read reply):
 * BAD_FC, a failed write, no value posted. */
void test_route_write_garbage_reply_posts_nothing(void) {
  const uint8_t readShaped[] = {0x01, 0x03, 0x02, 0x12, 0x34};
  tag_value_t v;
  modbus_decode_result_t res =
      modbus_decode_read(readShaped, sizeof(readShaped), 0x06, 1, TAG_UINT16, WORD_ABCD, &v);
  TEST_ASSERT_EQUAL(MODBUS_DECODE_BAD_FC, res);
  TEST_ASSERT_FALSE(modbus_reply_route_posts(modbus_reply_route_data(true, res)));

  const uint8_t shortEcho[] = {0x01};
  res = modbus_decode_read(shortEcho, sizeof(shortEcho), 0x06, 1, TAG_UINT16, WORD_ABCD, &v);
  TEST_ASSERT_FALSE(modbus_reply_route_posts(modbus_reply_route_data(true, res)));
}

void test_route_write_echo_frame_confirms(void) {
  const uint8_t echo06[] = {0x01, 0x06, 0x00, 0x10, 0x12, 0x34};
  const uint8_t echo05[] = {0x01, 0x05, 0x00, 0x01, 0xFF, 0x00};
  const uint8_t echo10[] = {0x01, 0x10, 0x00, 0x20, 0x00, 0x02};
  tag_value_t v;
  TEST_ASSERT_EQUAL(MODBUS_REPLY_WRITE_CONFIRMED,
                    modbus_reply_route_data(true, modbus_decode_read(echo06, sizeof(echo06), 0x06, 1,
                                                                     TAG_UINT16, WORD_ABCD, &v)));
  TEST_ASSERT_EQUAL(MODBUS_REPLY_WRITE_CONFIRMED,
                    modbus_reply_route_data(true, modbus_decode_read(echo05, sizeof(echo05), 0x05, 1,
                                                                     TAG_BOOL, WORD_ABCD, &v)));
  TEST_ASSERT_EQUAL(MODBUS_REPLY_WRITE_CONFIRMED,
                    modbus_reply_route_data(true, modbus_decode_read(echo10, sizeof(echo10), 0x10, 2,
                                                                     TAG_FLOAT32, WORD_CDAB, &v)));
}

/* ------------------------------------------------------------ write log limit */

void test_write_log_first_line_logged(void) {
  modbus_write_log_t s = {};
  uint32_t sup = 99;
  TEST_ASSERT_TRUE(modbus_write_log_take(&s, 1u, 1000u, &sup));
  TEST_ASSERT_EQUAL_UINT32(0u, sup);
}

void test_write_log_same_tag_limited_per_interval(void) {
  modbus_write_log_t s = {};
  uint32_t sup = 0;
  TEST_ASSERT_TRUE(modbus_write_log_take(&s, 1u, 1000u, &sup));
  TEST_ASSERT_FALSE(modbus_write_log_take(&s, 1u, 1100u, &sup));
  TEST_ASSERT_FALSE(modbus_write_log_take(&s, 1u, 1999u, &sup));
  TEST_ASSERT_TRUE(modbus_write_log_take(&s, 1u, 2000u, &sup));
  TEST_ASSERT_EQUAL_UINT32(2u, sup);
}

void test_write_log_other_tags_not_hidden(void) {
  modbus_write_log_t s = {};
  uint32_t sup = 0;
  TEST_ASSERT_TRUE(modbus_write_log_take(&s, 1u, 1000u, &sup));
  TEST_ASSERT_TRUE(modbus_write_log_take(&s, 2u, 1001u, &sup));
  TEST_ASSERT_TRUE(modbus_write_log_take(&s, 3u, 1002u, &sup));
  TEST_ASSERT_FALSE(modbus_write_log_take(&s, 2u, 1003u, &sup));
}

void test_write_log_full_table_evicts_oldest(void) {
  modbus_write_log_t s = {};
  uint32_t sup = 0;
  for (uint32_t i = 0; i < MODBUS_WRITE_LOG_SLOTS; i++) {
    TEST_ASSERT_TRUE(modbus_write_log_take(&s, 100u + i, 1000u + i, &sup));
  }
  // A new tag is logged at once and takes the slot of tag 100 (oldest).
  TEST_ASSERT_TRUE(modbus_write_log_take(&s, 500u, 1010u, &sup));
  TEST_ASSERT_EQUAL_UINT32(0u, sup);
  // Tag 101 is still limited; tag 100 lost its slot, so it is logged again.
  TEST_ASSERT_FALSE(modbus_write_log_take(&s, 101u, 1011u, &sup));
  TEST_ASSERT_TRUE(modbus_write_log_take(&s, 100u, 1012u, &sup));
}

void test_write_log_millis_wrap(void) {
  modbus_write_log_t s = {};
  uint32_t sup = 0;
  TEST_ASSERT_TRUE(modbus_write_log_take(&s, 1u, 0xFFFFFF00u, &sup));
  TEST_ASSERT_FALSE(modbus_write_log_take(&s, 1u, 0x00000010u, &sup));
  TEST_ASSERT_TRUE(modbus_write_log_take(&s, 1u, 0x00000400u, &sup));
  TEST_ASSERT_EQUAL_UINT32(1u, sup);
}

void test_write_log_null_state_always_logs(void) {
  uint32_t sup = 5;
  TEST_ASSERT_TRUE(modbus_write_log_take(NULL, 1u, 0u, &sup));
  TEST_ASSERT_EQUAL_UINT32(0u, sup);
  TEST_ASSERT_TRUE(modbus_write_log_take(NULL, 1u, 0u, NULL));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_token_read_is_tag_id);
  RUN_TEST(test_token_write_sets_top_bit);
  RUN_TEST(test_token_round_trip_boundaries);
  RUN_TEST(test_token_max_tag_id);
  RUN_TEST(test_token_refuses_tag_id_over_max);
  RUN_TEST(test_token_null_out_refused);
  RUN_TEST(test_token_write_bit_detection);
  RUN_TEST(test_token_read_and_write_differ_for_same_tag);
  RUN_TEST(test_route_read_value_posts_value);
  RUN_TEST(test_route_read_non_ok_posts_failure);
  RUN_TEST(test_route_write_echo_for_read_token_is_failure);
  RUN_TEST(test_route_write_echo_confirms);
  RUN_TEST(test_route_write_non_echo_fails_and_never_posts);
  RUN_TEST(test_route_write_read_shaped_reply_posts_no_value);
  RUN_TEST(test_route_error_by_operation);
  RUN_TEST(test_route_posts_only_for_read_routes);
  RUN_TEST(test_route_write_exception_frame);
  RUN_TEST(test_route_write_garbage_reply_posts_nothing);
  RUN_TEST(test_route_write_echo_frame_confirms);
  RUN_TEST(test_write_log_first_line_logged);
  RUN_TEST(test_write_log_same_tag_limited_per_interval);
  RUN_TEST(test_write_log_other_tags_not_hidden);
  RUN_TEST(test_write_log_full_table_evicts_oldest);
  RUN_TEST(test_write_log_millis_wrap);
  RUN_TEST(test_write_log_null_state_always_logs);
  return UNITY_END();
}
