// Host-side unit tests for the MQTT write command decision (ISS-013, ADR 0019).
// Run with:  pio test -e native -f test_subscriber_command

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <unity.h>

#include "subscriber_command.h"

static tag_config_t gTag;
static tag_value_t gOut;
static char gDetail[32];

static void make_tag(tag_type_t type) {
  memset(&gTag, 0, sizeof(gTag));
  gTag.tagId = 1;
  gTag.name = "cmd";
  gTag.unit = "";
  gTag.topic = "site/cmd";
  gTag.topicType = TAG_TOPIC_TYPE_SUBSCRIBE;
  gTag.source = TAG_SOURCE_MODBUS;
  gTag.access = TAG_ACCESS_WRITE_ONLY;
  gTag.dataType = type;
  gTag.acceptRetained = false;
}

static subscriber_cmd_result_t decode_r(tag_type_t type, bool retained, const char* json) {
  make_tag(type);
  memset(&gOut, 0xA5, sizeof(gOut));
  return subscriber_command_decode(&gTag, retained, json, strlen(json), &gOut, gDetail,
                                   sizeof(gDetail));
}

static subscriber_cmd_result_t decode(tag_type_t type, const char* json) {
  return decode_r(type, false, json);
}

void setUp(void) { memset(gDetail, 'x', sizeof(gDetail)); }
void tearDown(void) {}

/* ---- tag checks ---- */

void test_tag_publish_topic_is_not_command_tag(void) {
  make_tag(TAG_UINT16);
  gTag.topicType = TAG_TOPIC_TYPE_PUBLISH;
  const char* p = "{\"value\":1}";
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_NOT_COMMAND_TAG,
                    subscriber_command_decode(&gTag, false, p, strlen(p), &gOut, NULL, 0));
}

void test_tag_read_only_is_not_writable(void) {
  make_tag(TAG_UINT16);
  gTag.access = TAG_ACCESS_READ_ONLY;
  const char* p = "{\"value\":1}";
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_NOT_WRITABLE,
                    subscriber_command_decode(&gTag, false, p, strlen(p), &gOut, NULL, 0));
}

void test_tag_read_write_is_not_writable_yet_iss012(void) {
  make_tag(TAG_UINT16);
  gTag.access = TAG_ACCESS_READ_WRITE;
  const char* p = "{\"value\":1}";
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_NOT_WRITABLE,
                    subscriber_command_decode(&gTag, false, p, strlen(p), &gOut, NULL, 0));
}

void test_null_params_rejected(void) {
  make_tag(TAG_UINT16);
  const char* p = "{\"value\":1}";
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_INVALID_PARAM,
                    subscriber_command_decode(NULL, false, p, strlen(p), &gOut, NULL, 0));
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_INVALID_PARAM,
                    subscriber_command_decode(&gTag, false, NULL, 0, &gOut, NULL, 0));
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_INVALID_PARAM,
                    subscriber_command_decode(&gTag, false, p, strlen(p), NULL, NULL, 0));
}

void test_string_tag_unsupported(void) {
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_UNSUPPORTED_TYPE, decode(TAG_STRING, "{\"value\":\"a\"}"));
}

void test_unknown_type_unsupported(void) {
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_UNSUPPORTED_TYPE, decode((tag_type_t)99, "{\"value\":1}"));
}

/* ---- retained (ADR 0019) ---- */

void test_retained_ignored_by_default(void) {
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_IGNORED_RETAINED, decode_r(TAG_UINT16, true, "{\"value\":1}"));
}

void test_retained_checked_before_parsing(void) {
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_IGNORED_RETAINED, decode_r(TAG_UINT16, true, "garbage"));
}

void test_retained_does_not_write_out(void) {
  decode_r(TAG_UINT16, true, "{\"value\":1}");
  TEST_ASSERT_EQUAL_HEX16(0xA5A5, gOut.u16v);
}

void test_retained_accepted_when_tag_opts_in(void) {
  make_tag(TAG_UINT16);
  gTag.acceptRetained = true;
  const char* p = "{\"value\":7}";
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_OK,
                    subscriber_command_decode(&gTag, true, p, strlen(p), &gOut, NULL, 0));
  TEST_ASSERT_EQUAL_UINT16(7, gOut.u16v);
}

void test_retained_opt_in_still_validates(void) {
  make_tag(TAG_UINT16);
  gTag.acceptRetained = true;
  const char* p = "{\"value\":70000}";
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_OUT_OF_RANGE,
                    subscriber_command_decode(&gTag, true, p, strlen(p), &gOut, NULL, 0));
}

void test_not_retained_accepted_without_opt_in(void) {
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_OK, decode_r(TAG_UINT16, false, "{\"value\":1}"));
}

/* ---- payload / JSON shape ---- */

void test_empty_payload_invalid(void) {
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_INVALID_JSON, decode(TAG_UINT16, ""));
}

void test_syntax_error_invalid(void) {
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_INVALID_JSON, decode(TAG_UINT16, "{\"value\":}"));
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_INVALID_JSON, decode(TAG_UINT16, "value=1"));
}

void test_truncated_json_invalid(void) {
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_INVALID_JSON, decode(TAG_UINT16, "{\"value\":5000"));
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_INVALID_JSON, decode(TAG_UINT16, "{\"value\":1,\"x\":\"ab"));
}

void test_length_cuts_document_invalid(void) {
  // Bytes after len are not read: a document cut by len is incomplete.
  make_tag(TAG_UINT16);
  const char* p = "{\"value\":12345}";
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_INVALID_JSON,
                    subscriber_command_decode(&gTag, false, p, 12, &gOut, NULL, 0));
}

void test_not_nul_terminated_payload_ok(void) {
  make_tag(TAG_UINT16);
  char buf[16];
  memcpy(buf, "{\"value\":42}XXXX", 16);  // no NUL; len stops before XXXX
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_OK,
                    subscriber_command_decode(&gTag, false, buf, 12, &gOut, NULL, 0));
  TEST_ASSERT_EQUAL_UINT16(42, gOut.u16v);
}

void test_embedded_nul_invalid(void) {
  make_tag(TAG_UINT16);
  const char p[] = "{\"value\":1}\0{\"value\":2}";
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_INVALID_JSON,
                    subscriber_command_decode(&gTag, false, p, sizeof(p) - 1, &gOut, NULL, 0));
}

void test_trailing_whitespace_ok(void) {
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_OK, decode(TAG_UINT16, "  {\"value\":3} \r\n\t"));
  TEST_ASSERT_EQUAL_UINT16(3, gOut.u16v);
}

void test_trailing_garbage_invalid(void) {
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_INVALID_JSON, decode(TAG_UINT16, "{\"value\":1}x"));
}

void test_second_document_invalid(void) {
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_INVALID_JSON, decode(TAG_UINT16, "{\"value\":1}{\"value\":2}"));
}

void test_top_level_array_not_object(void) {
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_NOT_OBJECT, decode(TAG_UINT16, "[1]"));
}

void test_top_level_number_not_object(void) {
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_NOT_OBJECT, decode(TAG_UINT16, "1"));
}

void test_top_level_string_not_object(void) {
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_NOT_OBJECT, decode(TAG_UINT16, "\"1\""));
}

void test_top_level_null_not_object(void) {
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_NOT_OBJECT, decode(TAG_UINT16, "null"));
}

void test_missing_value(void) {
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_MISSING_VALUE, decode(TAG_UINT16, "{}"));
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_MISSING_VALUE, decode(TAG_UINT16, "{\"Value\":1}"));
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_MISSING_VALUE, decode(TAG_UINT16, "{\"val\":1}"));
}

void test_duplicate_value_rejected(void) {
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_DUPLICATE_VALUE,
                    decode(TAG_UINT16, "{\"value\":1,\"value\":70000}"));
}

void test_duplicate_value_other_key_forms_rejected(void) {
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_DUPLICATE_VALUE, decode(TAG_UINT16, "{'value':1,\"value\":2}"));
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_DUPLICATE_VALUE, decode(TAG_UINT16, "{value:1, \"value\" : 2}"));
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_DUPLICATE_VALUE,
                    decode(TAG_UINT16, "{\"value\":1,\"val\\u0075e\":2}"));
}

void test_value_word_inside_strings_not_counted(void) {
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_OK,
                    decode(TAG_UINT16, "{\"note\":\"\\\"value\\\":9, 'value'\",\"value\":4,\"v2\":'value'}"));
  TEST_ASSERT_EQUAL_UINT16(4, gOut.u16v);
}

void test_single_quoted_and_unquoted_key_accepted(void) {
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_OK, decode(TAG_UINT16, "{'value':11}"));
  TEST_ASSERT_EQUAL_UINT16(11, gOut.u16v);
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_OK, decode(TAG_UINT16, "{value:12}"));
  TEST_ASSERT_EQUAL_UINT16(12, gOut.u16v);
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_OK, decode(TAG_UINT16, "{\"val\\u0075e\":13}"));
  TEST_ASSERT_EQUAL_UINT16(13, gOut.u16v);
}

void test_extra_keys_ignored(void) {
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_OK, decode(TAG_UINT16, "{\"id\":5,\"value\":9,\"src\":\"scada\"}"));
  TEST_ASSERT_EQUAL_UINT16(9, gOut.u16v);
}

void test_nested_value_rejected(void) {
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_INVALID_JSON, decode(TAG_UINT16, "{\"value\":[1]}"));
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_INVALID_JSON, decode(TAG_UINT16, "{\"value\":{\"v\":1}}"));
}

void test_nested_extra_key_rejected(void) {
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_INVALID_JSON, decode(TAG_UINT16, "{\"value\":1,\"m\":{\"a\":1}}"));
}

void test_null_value_wrong_type(void) {
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_WRONG_TYPE, decode(TAG_UINT16, "{\"value\":null}"));
  TEST_ASSERT_EQUAL_STRING("null", gDetail);
}

void test_max_payload_length_accepted(void) {
  // {"value":1} padded with spaces to exactly the limit.
  char buf[SUBSCRIBER_CMD_MAX_PAYLOAD_LEN + 2];
  memset(buf, ' ', sizeof(buf));
  memcpy(buf, "{\"value\":1}", 11);
  make_tag(TAG_UINT16);
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_OK, subscriber_command_decode(&gTag, false, buf,
                                                                 SUBSCRIBER_CMD_MAX_PAYLOAD_LEN,
                                                                 &gOut, NULL, 0));
}

void test_payload_over_limit_too_long(void) {
  char buf[SUBSCRIBER_CMD_MAX_PAYLOAD_LEN + 2];
  memset(buf, ' ', sizeof(buf));
  memcpy(buf, "{\"value\":1}", 11);
  make_tag(TAG_UINT16);
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_TOO_LONG,
                    subscriber_command_decode(&gTag, false, buf,
                                              SUBSCRIBER_CMD_MAX_PAYLOAD_LEN + 1, &gOut, NULL, 0));
}

void test_too_long_does_not_write_out(void) {
  char buf[SUBSCRIBER_CMD_MAX_PAYLOAD_LEN + 2];
  memset(buf, ' ', sizeof(buf));
  memcpy(buf, "{\"value\":1}", 11);
  make_tag(TAG_UINT16);
  memset(&gOut, 0xA5, sizeof(gOut));
  subscriber_command_decode(&gTag, false, buf, sizeof(buf), &gOut, NULL, 0);
  TEST_ASSERT_EQUAL_HEX16(0xA5A5, gOut.u16v);
}

void test_nan_infinity_literals_invalid(void) {
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_INVALID_JSON, decode(TAG_FLOAT32, "{\"value\":NaN}"));
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_INVALID_JSON, decode(TAG_FLOAT32, "{\"value\":Infinity}"));
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_INVALID_JSON, decode(TAG_FLOAT32, "{\"value\":-Infinity}"));
}

/* ---- BOOL ---- */

void test_bool_true_false(void) {
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_OK, decode(TAG_BOOL, "{\"value\":true}"));
  TEST_ASSERT_TRUE(gOut.bv);
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_OK, decode(TAG_BOOL, "{\"value\":false}"));
  TEST_ASSERT_FALSE(gOut.bv);
}

void test_bool_numbers_0_1(void) {
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_OK, decode(TAG_BOOL, "{\"value\":1}"));
  TEST_ASSERT_TRUE(gOut.bv);
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_OK, decode(TAG_BOOL, "{\"value\":0}"));
  TEST_ASSERT_FALSE(gOut.bv);
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_OK, decode(TAG_BOOL, "{\"value\":1.0}"));
  TEST_ASSERT_TRUE(gOut.bv);
}

void test_bool_other_numbers_out_of_range(void) {
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_OUT_OF_RANGE, decode(TAG_BOOL, "{\"value\":2}"));
  TEST_ASSERT_EQUAL_STRING("2", gDetail);
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_OUT_OF_RANGE, decode(TAG_BOOL, "{\"value\":-1}"));
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_OUT_OF_RANGE, decode(TAG_BOOL, "{\"value\":0.5}"));
}

void test_bool_strings_wrong_type(void) {
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_WRONG_TYPE, decode(TAG_BOOL, "{\"value\":\"true\"}"));
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_WRONG_TYPE, decode(TAG_BOOL, "{\"value\":\"1\"}"));
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_WRONG_TYPE, decode(TAG_BOOL, "{\"value\":\"on\"}"));
}

/* ---- UINT16 ---- */

void test_u16_bounds(void) {
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_OK, decode(TAG_UINT16, "{\"value\":0}"));
  TEST_ASSERT_EQUAL_UINT16(0, gOut.u16v);
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_OK, decode(TAG_UINT16, "{\"value\":65535}"));
  TEST_ASSERT_EQUAL_UINT16(65535, gOut.u16v);
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_OUT_OF_RANGE, decode(TAG_UINT16, "{\"value\":65536}"));
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_OUT_OF_RANGE, decode(TAG_UINT16, "{\"value\":-1}"));
}

void test_u16_70000_rejected_not_wrapped(void) {
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_OUT_OF_RANGE, decode(TAG_UINT16, "{\"value\":70000}"));
  TEST_ASSERT_EQUAL_STRING("70000", gDetail);
  TEST_ASSERT_EQUAL_HEX16(0xA5A5, gOut.u16v);
}

void test_u16_wrong_types(void) {
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_WRONG_TYPE, decode(TAG_UINT16, "{\"value\":\"abc\"}"));
  TEST_ASSERT_EQUAL_STRING("\"abc\"", gDetail);
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_WRONG_TYPE, decode(TAG_UINT16, "{\"value\":\"5\"}"));
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_WRONG_TYPE, decode(TAG_UINT16, "{\"value\":true}"));
}

void test_u16_fraction_not_integer(void) {
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_NOT_INTEGER, decode(TAG_UINT16, "{\"value\":5.5}"));
  TEST_ASSERT_EQUAL_STRING("5.5", gDetail);
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_NOT_INTEGER, decode(TAG_UINT16, "{\"value\":0.0001}"));
}

void test_u16_integral_float_accepted(void) {
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_OK, decode(TAG_UINT16, "{\"value\":5.0}"));
  TEST_ASSERT_EQUAL_UINT16(5, gOut.u16v);
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_OK, decode(TAG_UINT16, "{\"value\":1e3}"));
  TEST_ASSERT_EQUAL_UINT16(1000, gOut.u16v);
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_OK, decode(TAG_UINT16, "{\"value\":-0.0}"));
  TEST_ASSERT_EQUAL_UINT16(0, gOut.u16v);
}

void test_u16_integral_float_out_of_range(void) {
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_OUT_OF_RANGE, decode(TAG_UINT16, "{\"value\":65536.0}"));
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_OUT_OF_RANGE, decode(TAG_UINT16, "{\"value\":-1.0}"));
}

void test_int_huge_numbers_out_of_range(void) {
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_OUT_OF_RANGE, decode(TAG_UINT32, "{\"value\":18446744073709551615}"));
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_OUT_OF_RANGE, decode(TAG_UINT32, "{\"value\":99999999999999999999999}"));
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_OUT_OF_RANGE, decode(TAG_INT32, "{\"value\":-99999999999999999999999}"));
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_OUT_OF_RANGE, decode(TAG_INT32, "{\"value\":1e400}"));
}

/* ---- INT16 ---- */

void test_i16_bounds(void) {
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_OK, decode(TAG_INT16, "{\"value\":0}"));
  TEST_ASSERT_EQUAL_INT16(0, gOut.i16v);
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_OK, decode(TAG_INT16, "{\"value\":32767}"));
  TEST_ASSERT_EQUAL_INT16(32767, gOut.i16v);
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_OK, decode(TAG_INT16, "{\"value\":-32768}"));
  TEST_ASSERT_EQUAL_INT16(-32768, gOut.i16v);
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_OUT_OF_RANGE, decode(TAG_INT16, "{\"value\":32768}"));
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_OUT_OF_RANGE, decode(TAG_INT16, "{\"value\":-32769}"));
}

void test_i16_wrong_types(void) {
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_WRONG_TYPE, decode(TAG_INT16, "{\"value\":\"-1\"}"));
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_WRONG_TYPE, decode(TAG_INT16, "{\"value\":false}"));
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_NOT_INTEGER, decode(TAG_INT16, "{\"value\":-1.5}"));
}

/* ---- UINT32 ---- */

void test_u32_bounds(void) {
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_OK, decode(TAG_UINT32, "{\"value\":0}"));
  TEST_ASSERT_EQUAL_UINT32(0u, gOut.u32v);
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_OK, decode(TAG_UINT32, "{\"value\":4294967295}"));
  TEST_ASSERT_EQUAL_UINT32(4294967295u, gOut.u32v);
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_OUT_OF_RANGE, decode(TAG_UINT32, "{\"value\":4294967296}"));
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_OUT_OF_RANGE, decode(TAG_UINT32, "{\"value\":-1}"));
}

void test_u32_wrong_types(void) {
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_WRONG_TYPE, decode(TAG_UINT32, "{\"value\":\"7\"}"));
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_WRONG_TYPE, decode(TAG_UINT32, "{\"value\":true}"));
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_NOT_INTEGER, decode(TAG_UINT32, "{\"value\":4294967294.5}"));
}

/* ---- INT32 ---- */

void test_i32_bounds(void) {
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_OK, decode(TAG_INT32, "{\"value\":0}"));
  TEST_ASSERT_EQUAL_INT32(0, gOut.i32v);
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_OK, decode(TAG_INT32, "{\"value\":2147483647}"));
  TEST_ASSERT_EQUAL_INT32(2147483647, gOut.i32v);
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_OK, decode(TAG_INT32, "{\"value\":-2147483648}"));
  TEST_ASSERT_EQUAL_INT32(INT32_MIN, gOut.i32v);
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_OUT_OF_RANGE, decode(TAG_INT32, "{\"value\":2147483648}"));
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_OUT_OF_RANGE, decode(TAG_INT32, "{\"value\":-2147483649}"));
}

void test_i32_wrong_types(void) {
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_WRONG_TYPE, decode(TAG_INT32, "{\"value\":\"x\"}"));
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_WRONG_TYPE, decode(TAG_INT32, "{\"value\":null}"));
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_NOT_INTEGER, decode(TAG_INT32, "{\"value\":2.25}"));
}

/* ---- FLOAT32 ---- */

void test_f32_values(void) {
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_OK, decode(TAG_FLOAT32, "{\"value\":21.5}"));
  TEST_ASSERT_EQUAL_FLOAT(21.5f, gOut.f32v);
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_OK, decode(TAG_FLOAT32, "{\"value\":-3}"));
  TEST_ASSERT_EQUAL_FLOAT(-3.0f, gOut.f32v);
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_OK, decode(TAG_FLOAT32, "{\"value\":0}"));
  TEST_ASSERT_EQUAL_FLOAT(0.0f, gOut.f32v);
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_OK, decode(TAG_FLOAT32, "{\"value\":4294967295}"));
  TEST_ASSERT_EQUAL_FLOAT(4294967295.0f, gOut.f32v);
}

void test_f32_range(void) {
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_OK, decode(TAG_FLOAT32, "{\"value\":3.4e38}"));
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_OK, decode(TAG_FLOAT32, "{\"value\":-3.4e38}"));
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_OUT_OF_RANGE, decode(TAG_FLOAT32, "{\"value\":1e39}"));
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_OUT_OF_RANGE, decode(TAG_FLOAT32, "{\"value\":-1e39}"));
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_OUT_OF_RANGE, decode(TAG_FLOAT32, "{\"value\":1e400}"));
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_OUT_OF_RANGE, decode(TAG_FLOAT32, "{\"value\":1e-50}"));
}

static uint32_t f32_bits(float f) {
  uint32_t b;
  memcpy(&b, &f, sizeof(b));
  return b;
}

void test_f32_negative_zero_normalised(void) {
  // A slave reading the register pair as an integer would see 0x80000000.
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_OK, decode(TAG_FLOAT32, "{\"value\":-0.0}"));
  TEST_ASSERT_EQUAL_HEX32(0x00000000u, f32_bits(gOut.f32v));
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_OK, decode(TAG_FLOAT32, "{\"value\":-0}"));
  TEST_ASSERT_EQUAL_HEX32(0x00000000u, f32_bits(gOut.f32v));
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_OK, decode(TAG_FLOAT32, "{\"value\":-1e-400}"));
  TEST_ASSERT_EQUAL_HEX32(0x00000000u, f32_bits(gOut.f32v));
}

void test_f32_wrong_types(void) {
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_WRONG_TYPE, decode(TAG_FLOAT32, "{\"value\":\"1.5\"}"));
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_WRONG_TYPE, decode(TAG_FLOAT32, "{\"value\":true}"));
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_WRONG_TYPE, decode(TAG_FLOAT32, "{\"value\":null}"));
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_WRONG_TYPE, decode(TAG_FLOAT32, "{\"value\":\"NaN\"}"));
}

/* ---- detail text ---- */

void test_detail_empty_on_ok_and_non_value_errors(void) {
  decode(TAG_UINT16, "{\"value\":1}");
  TEST_ASSERT_EQUAL_STRING("", gDetail);
  decode(TAG_UINT16, "{}");
  TEST_ASSERT_EQUAL_STRING("", gDetail);
  decode_r(TAG_UINT16, true, "{\"value\":1}");
  TEST_ASSERT_EQUAL_STRING("", gDetail);
}

void test_detail_truncated_and_terminated(void) {
  make_tag(TAG_UINT16);
  char small[4];
  const char* p = "{\"value\":\"abcdefgh\"}";
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_WRONG_TYPE,
                    subscriber_command_decode(&gTag, false, p, strlen(p), &gOut, small, sizeof(small)));
  TEST_ASSERT_EQUAL_STRING("\"ab", small);
}

void test_result_and_type_names(void) {
  TEST_ASSERT_EQUAL_STRING("out of range", subscriber_cmd_result_str(SUBSCRIBER_CMD_OUT_OF_RANGE));
  TEST_ASSERT_EQUAL_STRING("retained (acceptRetained false)",
                           subscriber_cmd_result_str(SUBSCRIBER_CMD_IGNORED_RETAINED));
  TEST_ASSERT_EQUAL_STRING("unknown", subscriber_cmd_result_str((subscriber_cmd_result_t)0));
  TEST_ASSERT_EQUAL_STRING("UINT16", subscriber_cmd_type_name(TAG_UINT16));
  TEST_ASSERT_EQUAL_STRING("UNKNOWN", subscriber_cmd_type_name((tag_type_t)0));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_tag_publish_topic_is_not_command_tag);
  RUN_TEST(test_tag_read_only_is_not_writable);
  RUN_TEST(test_tag_read_write_is_not_writable_yet_iss012);
  RUN_TEST(test_null_params_rejected);
  RUN_TEST(test_string_tag_unsupported);
  RUN_TEST(test_unknown_type_unsupported);
  RUN_TEST(test_retained_ignored_by_default);
  RUN_TEST(test_retained_checked_before_parsing);
  RUN_TEST(test_retained_does_not_write_out);
  RUN_TEST(test_retained_accepted_when_tag_opts_in);
  RUN_TEST(test_retained_opt_in_still_validates);
  RUN_TEST(test_not_retained_accepted_without_opt_in);
  RUN_TEST(test_empty_payload_invalid);
  RUN_TEST(test_syntax_error_invalid);
  RUN_TEST(test_truncated_json_invalid);
  RUN_TEST(test_length_cuts_document_invalid);
  RUN_TEST(test_not_nul_terminated_payload_ok);
  RUN_TEST(test_embedded_nul_invalid);
  RUN_TEST(test_trailing_whitespace_ok);
  RUN_TEST(test_trailing_garbage_invalid);
  RUN_TEST(test_second_document_invalid);
  RUN_TEST(test_top_level_array_not_object);
  RUN_TEST(test_top_level_number_not_object);
  RUN_TEST(test_top_level_string_not_object);
  RUN_TEST(test_top_level_null_not_object);
  RUN_TEST(test_missing_value);
  RUN_TEST(test_duplicate_value_rejected);
  RUN_TEST(test_duplicate_value_other_key_forms_rejected);
  RUN_TEST(test_value_word_inside_strings_not_counted);
  RUN_TEST(test_single_quoted_and_unquoted_key_accepted);
  RUN_TEST(test_extra_keys_ignored);
  RUN_TEST(test_nested_value_rejected);
  RUN_TEST(test_nested_extra_key_rejected);
  RUN_TEST(test_null_value_wrong_type);
  RUN_TEST(test_max_payload_length_accepted);
  RUN_TEST(test_payload_over_limit_too_long);
  RUN_TEST(test_too_long_does_not_write_out);
  RUN_TEST(test_nan_infinity_literals_invalid);
  RUN_TEST(test_bool_true_false);
  RUN_TEST(test_bool_numbers_0_1);
  RUN_TEST(test_bool_other_numbers_out_of_range);
  RUN_TEST(test_bool_strings_wrong_type);
  RUN_TEST(test_u16_bounds);
  RUN_TEST(test_u16_70000_rejected_not_wrapped);
  RUN_TEST(test_u16_wrong_types);
  RUN_TEST(test_u16_fraction_not_integer);
  RUN_TEST(test_u16_integral_float_accepted);
  RUN_TEST(test_u16_integral_float_out_of_range);
  RUN_TEST(test_int_huge_numbers_out_of_range);
  RUN_TEST(test_i16_bounds);
  RUN_TEST(test_i16_wrong_types);
  RUN_TEST(test_u32_bounds);
  RUN_TEST(test_u32_wrong_types);
  RUN_TEST(test_i32_bounds);
  RUN_TEST(test_i32_wrong_types);
  RUN_TEST(test_f32_values);
  RUN_TEST(test_f32_range);
  RUN_TEST(test_f32_negative_zero_normalised);
  RUN_TEST(test_f32_wrong_types);
  RUN_TEST(test_detail_empty_on_ok_and_non_value_errors);
  RUN_TEST(test_detail_truncated_and_terminated);
  RUN_TEST(test_result_and_type_names);
  return UNITY_END();
}
