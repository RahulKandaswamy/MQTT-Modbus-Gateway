// Host-side unit tests for the configuration save replies (web_config_api).
// Run with:  pio test -e native -f test_web_config_api

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unity.h>

#include <ArduinoJson.h>

#include "web_config_api.h"

static config_status_t gRes;
static char gOut[WEB_CONFIG_API_JSON_MAX_LEN + 1];
static JsonDocument gDoc;
static uint32_t gRetry;

static void add_fault(const char* msg) {
  if (gRes.faultCount < CONFIG_MAX_FAULTS) {
    snprintf(gRes.faults[gRes.faultCount], CONFIG_FAULT_MSG_LEN, "%s", msg);
    gRes.faultCount++;
  }
  gRes.faultTotal++;
}

// Builds the reply into gOut, checks it is valid JSON, parses it into gDoc.
static int reply(web_config_op_t op, sys_status_t st, const config_status_t* res, bool rebooting) {
  gRetry = 12345;
  memset(gOut, 'X', sizeof(gOut));
  int code = web_config_api_reply(op, st, res, rebooting, gOut, sizeof(gOut), &gRetry);
  TEST_ASSERT_TRUE(strlen(gOut) <= WEB_CONFIG_API_JSON_MAX_LEN);
  gDoc.clear();
  TEST_ASSERT_TRUE(deserializeJson(gDoc, (const char*)gOut) == DeserializationError::Ok);
  return code;
}

void setUp(void) { memset(&gRes, 0, sizeof(gRes)); }
void tearDown(void) {}

// ------------------------------------------------------------- per status

void test_ok_rebooting_exact_body(void) {
  TEST_ASSERT_EQUAL(200, reply(WEB_CONFIG_OP_SAVE, SYS_OK, &gRes, true));
  TEST_ASSERT_EQUAL_STRING(
      "{\"status\":\"ok\",\"message\":\"Saved. Rebooting...\",\"rebooting\":true}", gOut);
  TEST_ASSERT_EQUAL(0, gRetry);
}

void test_ok_not_rebooting_tells_user_to_reboot(void) {
  TEST_ASSERT_EQUAL(200, reply(WEB_CONFIG_OP_UPLOAD, SYS_OK, &gRes, false));
  TEST_ASSERT_EQUAL_STRING(
      "{\"status\":\"ok\",\"message\":\"Saved. Reboot the device to apply.\",\"rebooting\":false}",
      gOut);
}

void test_only_ok_has_rebooting_flag(void) {
  reply(WEB_CONFIG_OP_SAVE, SYS_ERR_BUSY, &gRes, true);
  TEST_ASSERT_FALSE(gDoc["rebooting"].is<bool>());
  reply(WEB_CONFIG_OP_SAVE, SYS_ERR_INVALID_PARAM, &gRes, true);
  TEST_ASSERT_FALSE(gDoc["rebooting"].is<bool>());
}

void test_invalid_param_lists_faults_and_total(void) {
  add_fault("system_config.json: wifi.ssid missing");
  add_fault("mqtt.port: out of range");
  gRes.faultTotal = 5;
  TEST_ASSERT_EQUAL(400, reply(WEB_CONFIG_OP_SAVE, SYS_ERR_INVALID_PARAM, &gRes, true));
  TEST_ASSERT_EQUAL_STRING(
      "{\"status\":\"error\",\"message\":\"Configuration rejected\","
      "\"faults\":[\"system_config.json: wifi.ssid missing\",\"mqtt.port: out of range\"],"
      "\"faultTotal\":5}",
      gOut);
  TEST_ASSERT_EQUAL(0, gRetry);
}

void test_invalid_param_without_result_has_empty_list(void) {
  TEST_ASSERT_EQUAL(400, reply(WEB_CONFIG_OP_UPLOAD, SYS_ERR_INVALID_PARAM, NULL, false));
  TEST_ASSERT_EQUAL_STRING("Configuration rejected", gDoc["message"].as<const char*>());
  TEST_ASSERT_EQUAL(0, gDoc["faults"].size());
  TEST_ASSERT_EQUAL(0, gDoc["faultTotal"].as<int>());
}

void test_no_memory_is_503_with_retry_after(void) {
  add_fault("system_config.json: out of memory");  // not listed for 503
  TEST_ASSERT_EQUAL(503, reply(WEB_CONFIG_OP_SAVE, SYS_ERR_NO_MEMORY, &gRes, true));
  TEST_ASSERT_EQUAL_STRING(
      "{\"status\":\"error\",\"message\":\"Not enough memory, try again\"}", gOut);
  TEST_ASSERT_EQUAL(WEB_CONFIG_API_RETRY_AFTER_S, gRetry);
}

void test_busy_is_409(void) {
  TEST_ASSERT_EQUAL(409, reply(WEB_CONFIG_OP_UPLOAD_BEGIN, SYS_ERR_BUSY, &gRes, true));
  TEST_ASSERT_EQUAL_STRING(
      "{\"status\":\"error\",\"message\":\"Another save is in progress\"}", gOut);
  TEST_ASSERT_EQUAL(0, gRetry);
}

void test_fail_is_500_with_faults_without_total(void) {
  add_fault("system_config.json: save failed, cannot rename");
  TEST_ASSERT_EQUAL(500, reply(WEB_CONFIG_OP_SAVE, SYS_ERR_FAIL, &gRes, true));
  TEST_ASSERT_EQUAL_STRING(
      "{\"status\":\"error\",\"message\":\"Saving failed\","
      "\"faults\":[\"system_config.json: save failed, cannot rename\"]}",
      gOut);
}

void test_invalid_state_save_is_503_not_ready(void) {
  TEST_ASSERT_EQUAL(503, reply(WEB_CONFIG_OP_SAVE, SYS_ERR_INVALID_STATE, &gRes, true));
  TEST_ASSERT_EQUAL_STRING("Configuration storage not ready", gDoc["message"].as<const char*>());
  TEST_ASSERT_EQUAL(0, gRetry);
}

void test_invalid_state_upload_begin_is_503_not_ready(void) {
  TEST_ASSERT_EQUAL(503, reply(WEB_CONFIG_OP_UPLOAD_BEGIN, SYS_ERR_INVALID_STATE, &gRes, true));
  TEST_ASSERT_EQUAL_STRING("Configuration storage not ready", gDoc["message"].as<const char*>());
}

void test_invalid_state_upload_is_409_expired(void) {
  add_fault("tag_config.json: upload not active");
  TEST_ASSERT_EQUAL(409, reply(WEB_CONFIG_OP_UPLOAD, SYS_ERR_INVALID_STATE, &gRes, true));
  TEST_ASSERT_EQUAL_STRING(
      "{\"status\":\"error\",\"message\":\"Upload expired or not started\"}", gOut);
}

void test_unexpected_status_is_500(void) {
  TEST_ASSERT_EQUAL(500, reply(WEB_CONFIG_OP_SAVE, SYS_ERR_TIMEOUT, &gRes, true));
  TEST_ASSERT_EQUAL_STRING("Saving failed", gDoc["message"].as<const char*>());
  TEST_ASSERT_EQUAL(500, reply(WEB_CONFIG_OP_UPLOAD, SYS_ERR_NOT_FOUND, NULL, true));
  TEST_ASSERT_EQUAL(500, reply(WEB_CONFIG_OP_SAVE, (sys_status_t)99, NULL, true));
  TEST_ASSERT_EQUAL(0, gDoc["faults"].size());
}

// -------------------------------------------------------- fault list safety

void test_fault_list_is_capped_total_kept(void) {
  char msg[CONFIG_FAULT_MSG_LEN];
  for (int i = 0; i < 20; i++) {
    snprintf(msg, sizeof(msg), "tag[%d]: invalid tagId", i);
    add_fault(msg);
  }
  TEST_ASSERT_EQUAL(400, reply(WEB_CONFIG_OP_UPLOAD, SYS_ERR_INVALID_PARAM, &gRes, true));
  TEST_ASSERT_EQUAL(CONFIG_MAX_FAULTS, gDoc["faults"].size());
  TEST_ASSERT_EQUAL(20, gDoc["faultTotal"].as<int>());
  TEST_ASSERT_EQUAL_STRING("tag[7]: invalid tagId", gDoc["faults"][7].as<const char*>());
}

void test_corrupt_fault_count_is_clamped(void) {
  for (int i = 0; i < CONFIG_MAX_FAULTS; i++) add_fault("x");
  gRes.faultCount = 200;
  TEST_ASSERT_EQUAL(500, reply(WEB_CONFIG_OP_SAVE, SYS_ERR_FAIL, &gRes, true));
  TEST_ASSERT_EQUAL(CONFIG_MAX_FAULTS, gDoc["faults"].size());
}

void test_unsafe_and_unterminated_fault_is_sanitised(void) {
  add_fault("x");
  memset(gRes.faults[0], 'A', CONFIG_FAULT_MSG_LEN);  // no NUL in the buffer
  gRes.faults[0][1] = '\n';
  gRes.faults[0][2] = (char)0xC3;
  gRes.faults[0][3] = '"';
  gRes.faults[0][4] = '<';
  gRes.faults[0][5] = 0x7F;
  TEST_ASSERT_EQUAL(400, reply(WEB_CONFIG_OP_SAVE, SYS_ERR_INVALID_PARAM, &gRes, true));
  const char* m = gDoc["faults"][0];
  TEST_ASSERT_EQUAL(CONFIG_FAULT_MSG_LEN - 1, strlen(m));
  TEST_ASSERT_EQUAL_STRING_LEN("A??\"<?A", m, 7);
}

void test_worst_case_fits_max_len(void) {
  gRes.faultCount = CONFIG_MAX_FAULTS;
  gRes.faultTotal = 65535;
  for (int i = 0; i < CONFIG_MAX_FAULTS; i++) {
    memset(gRes.faults[i], '"', CONFIG_FAULT_MSG_LEN - 1);  // each escaped to 2 bytes
    gRes.faults[i][CONFIG_FAULT_MSG_LEN - 1] = '\0';
  }
  reply(WEB_CONFIG_OP_SAVE, SYS_ERR_INVALID_PARAM, &gRes, true);
  size_t a = strlen(gOut);
  reply(WEB_CONFIG_OP_SAVE, SYS_ERR_FAIL, &gRes, true);
  size_t b = strlen(gOut);
  TEST_ASSERT_LESS_OR_EQUAL(WEB_CONFIG_API_JSON_MAX_LEN, a);
  TEST_ASSERT_LESS_OR_EQUAL(WEB_CONFIG_API_JSON_MAX_LEN, b);
  TEST_ASSERT_EQUAL(CONFIG_MAX_FAULTS, gDoc["faults"].size());
  char m[64];
  snprintf(m, sizeof(m), "worst case %u / %u bytes", (unsigned)a, (unsigned)b);
  TEST_MESSAGE(m);
}

void test_small_buffer_falls_back_to_short_body(void) {
  for (int i = 0; i < CONFIG_MAX_FAULTS; i++) add_fault("tag[1]: a fairly long fault message here");
  char small[80];
  int code = web_config_api_reply(WEB_CONFIG_OP_SAVE, SYS_ERR_INVALID_PARAM, &gRes, true, small,
                                  sizeof(small), NULL);
  TEST_ASSERT_EQUAL(400, code);
  JsonDocument d;
  TEST_ASSERT_TRUE(deserializeJson(d, (const char*)small) == DeserializationError::Ok);
  TEST_ASSERT_EQUAL_STRING("Configuration rejected", d["message"].as<const char*>());
  TEST_ASSERT_FALSE(d["faults"].is<JsonArray>());

  char tiny[4];
  code = web_config_api_reply(WEB_CONFIG_OP_SAVE, SYS_ERR_BUSY, &gRes, true, tiny, sizeof(tiny), NULL);
  TEST_ASSERT_EQUAL(409, code);
  TEST_ASSERT_EQUAL_STRING("", tiny);
}

void test_null_output_still_returns_code(void) {
  TEST_ASSERT_EQUAL(503, web_config_api_reply(WEB_CONFIG_OP_SAVE, SYS_ERR_NO_MEMORY, NULL, true,
                                              NULL, 0, NULL));
}

// ------------------------------------------------------------------ helpers

void test_reboot_gate_refuses_while_reboot_pending(void) {
  char out[96];
  memset(out, 'X', sizeof(out));
  TEST_ASSERT_EQUAL(503, web_config_api_reboot_gate(true, out, sizeof(out)));
  TEST_ASSERT_EQUAL_STRING("{\"status\":\"error\",\"message\":\"Device is rebooting\"}", out);
}

void test_reboot_gate_passes_without_pending_reboot(void) {
  char out[96] = "untouched";
  TEST_ASSERT_EQUAL(0, web_config_api_reboot_gate(false, out, sizeof(out)));
  TEST_ASSERT_EQUAL_STRING("untouched", out);
}

void test_reboot_gate_small_or_null_buffer(void) {
  char tiny[8];
  TEST_ASSERT_EQUAL(503, web_config_api_reboot_gate(true, tiny, sizeof(tiny)));
  TEST_ASSERT_EQUAL_STRING("", tiny);
  TEST_ASSERT_EQUAL(503, web_config_api_reboot_gate(true, NULL, 0));
}

void test_too_large_body(void) {
  char out[96];
  TEST_ASSERT_EQUAL(413, web_config_api_too_large(16384, out, sizeof(out)));
  TEST_ASSERT_EQUAL_STRING("{\"status\":\"error\",\"message\":\"Too large (max 16384 bytes)\"}", out);
}

void test_set_fault_resets_and_records_one(void) {
  add_fault("old");
  gRes.faultTotal = 9;
  gRes.noMemory = true;
  web_config_api_set_fault(&gRes, "tag_config.json: upload incomplete");
  TEST_ASSERT_EQUAL(1, gRes.faultCount);
  TEST_ASSERT_EQUAL(1, gRes.faultTotal);
  TEST_ASSERT_FALSE(gRes.noMemory);
  TEST_ASSERT_EQUAL_STRING("tag_config.json: upload incomplete", gRes.faults[0]);
}

void test_set_fault_truncates_long_message(void) {
  char longMsg[200];
  memset(longMsg, 'b', sizeof(longMsg) - 1);
  longMsg[sizeof(longMsg) - 1] = '\0';
  web_config_api_set_fault(&gRes, longMsg);
  TEST_ASSERT_EQUAL(CONFIG_FAULT_MSG_LEN - 1, strlen(gRes.faults[0]));
  web_config_api_set_fault(NULL, "x");  // no crash
  web_config_api_set_fault(&gRes, NULL);
  TEST_ASSERT_EQUAL(1, gRes.faultCount);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_ok_rebooting_exact_body);
  RUN_TEST(test_ok_not_rebooting_tells_user_to_reboot);
  RUN_TEST(test_only_ok_has_rebooting_flag);
  RUN_TEST(test_invalid_param_lists_faults_and_total);
  RUN_TEST(test_invalid_param_without_result_has_empty_list);
  RUN_TEST(test_no_memory_is_503_with_retry_after);
  RUN_TEST(test_busy_is_409);
  RUN_TEST(test_fail_is_500_with_faults_without_total);
  RUN_TEST(test_invalid_state_save_is_503_not_ready);
  RUN_TEST(test_invalid_state_upload_begin_is_503_not_ready);
  RUN_TEST(test_invalid_state_upload_is_409_expired);
  RUN_TEST(test_unexpected_status_is_500);
  RUN_TEST(test_fault_list_is_capped_total_kept);
  RUN_TEST(test_corrupt_fault_count_is_clamped);
  RUN_TEST(test_unsafe_and_unterminated_fault_is_sanitised);
  RUN_TEST(test_worst_case_fits_max_len);
  RUN_TEST(test_small_buffer_falls_back_to_short_body);
  RUN_TEST(test_null_output_still_returns_code);
  RUN_TEST(test_reboot_gate_refuses_while_reboot_pending);
  RUN_TEST(test_reboot_gate_passes_without_pending_reboot);
  RUN_TEST(test_reboot_gate_small_or_null_buffer);
  RUN_TEST(test_too_large_body);
  RUN_TEST(test_set_fault_resets_and_records_one);
  RUN_TEST(test_set_fault_truncates_long_message);
  return UNITY_END();
}
