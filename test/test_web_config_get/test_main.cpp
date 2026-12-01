// Host-side unit tests for the GET /api/config reply (web_config_api_get_reply):
// the running system configuration, not the file on LittleFS (ISS-029).
// Run with:  pio test -e native -f test_web_config_get

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unity.h>

#include <ArduinoJson.h>

#include "config_parse.h"
#include "web_config_api.h"

static config_system_t gCfg;
static config_system_t gBack;
static config_status_t gSt;
static char gOut[WEB_CONFIG_GET_JSON_MAX_LEN + 1];
static uint32_t gRetry;
static sys_status_t gRc;

// Allocator that fails after `allowed` successful (re)allocations.
class FailingAllocator : public ArduinoJson::Allocator {
 public:
  explicit FailingAllocator(int allowed) : allowed_(allowed) {}
  void* allocate(size_t n) override {
    if (allowed_-- <= 0) return NULL;
    return malloc(n);
  }
  void deallocate(void* p) override { free(p); }
  void* reallocate(void* p, size_t n) override {
    if (allowed_-- <= 0) return NULL;
    return realloc(p, n);
  }

 private:
  int allowed_;
};

static int get(const config_system_t* cfg, ArduinoJson::Allocator* alloc, char* out,
               size_t outSize) {
  gRetry = 12345;
  gRc = (sys_status_t)99;
  if (out != NULL && outSize > 0) memset(out, 'X', outSize);
  return web_config_api_get_reply(cfg, alloc, out, outSize, &gRetry, &gRc);
}

// Fills buf (size cap) with cap - 1 copies of c: the longest accepted string.
static void fill(char* buf, size_t cap, char c) {
  memset(buf, c, cap - 1);
  buf[cap - 1] = '\0';
}

static void fill_all_strings(config_system_t* c, char ch) {
  fill(c->wifi.ssid, sizeof(c->wifi.ssid), ch);
  fill(c->wifi.password, sizeof(c->wifi.password), ch);
  fill(c->mqtt.broker, sizeof(c->mqtt.broker), ch);
  fill(c->mqtt.username, sizeof(c->mqtt.username), ch);
  fill(c->mqtt.password, sizeof(c->mqtt.password), ch);
  fill(c->mqtt.clientId, sizeof(c->mqtt.clientId), ch);
  fill(c->portalUsername, sizeof(c->portalUsername), ch);
  fill(c->portalPassword, sizeof(c->portalPassword), ch);
}

static void widest_numbers(config_system_t* c) {
  c->wifi.reconnectTimeoutMs = 4294967295u;
  c->mqtt.port = 65535;
  c->mqtt.keepAlive = 65535;
  c->modbus.baudrate = 4294967295u;
  c->modbus.serialConfig = CONFIG_SERIAL_8N2;
  c->modbus.txPin = 255;
  c->modbus.rxPin = 255;
  c->modbus.timeoutMs = 65535;
  c->scanIntervalMs = 4294967295u;
  c->publishIntervalMs = 4294967295u;
  c->wifi.autoReconnect = false;
  c->mqtt.secure = false;
  c->mqtt.cleanSession = false;
  c->mqtt.autoReconnect = false;
}

static void assert_same(const config_system_t* a, const config_system_t* b) {
  TEST_ASSERT_EQUAL_STRING(a->wifi.ssid, b->wifi.ssid);
  TEST_ASSERT_EQUAL_STRING(a->wifi.password, b->wifi.password);
  TEST_ASSERT_EQUAL(a->wifi.autoReconnect, b->wifi.autoReconnect);
  TEST_ASSERT_EQUAL_UINT32(a->wifi.reconnectTimeoutMs, b->wifi.reconnectTimeoutMs);
  TEST_ASSERT_EQUAL_STRING(a->mqtt.broker, b->mqtt.broker);
  TEST_ASSERT_EQUAL_UINT16(a->mqtt.port, b->mqtt.port);
  TEST_ASSERT_EQUAL_STRING(a->mqtt.username, b->mqtt.username);
  TEST_ASSERT_EQUAL_STRING(a->mqtt.password, b->mqtt.password);
  TEST_ASSERT_EQUAL_STRING(a->mqtt.clientId, b->mqtt.clientId);
  TEST_ASSERT_EQUAL(a->mqtt.secure, b->mqtt.secure);
  TEST_ASSERT_EQUAL(a->mqtt.cleanSession, b->mqtt.cleanSession);
  TEST_ASSERT_EQUAL(a->mqtt.autoReconnect, b->mqtt.autoReconnect);
  TEST_ASSERT_EQUAL_UINT16(a->mqtt.keepAlive, b->mqtt.keepAlive);
  TEST_ASSERT_EQUAL_UINT32(a->modbus.baudrate, b->modbus.baudrate);
  TEST_ASSERT_EQUAL(a->modbus.serialConfig, b->modbus.serialConfig);
  TEST_ASSERT_EQUAL_UINT8(a->modbus.txPin, b->modbus.txPin);
  TEST_ASSERT_EQUAL_UINT8(a->modbus.rxPin, b->modbus.rxPin);
  TEST_ASSERT_EQUAL_UINT16(a->modbus.timeoutMs, b->modbus.timeoutMs);
  TEST_ASSERT_EQUAL_UINT32(a->scanIntervalMs, b->scanIntervalMs);
  TEST_ASSERT_EQUAL_UINT32(a->publishIntervalMs, b->publishIntervalMs);
  TEST_ASSERT_EQUAL_STRING(a->portalUsername, b->portalUsername);
  TEST_ASSERT_EQUAL_STRING(a->portalPassword, b->portalPassword);
}

// The reply, sent back unchanged as POST /api/config, passes the save
// validation with no fault and gives back the same configuration.
static void assert_save_accepts_reply(const config_system_t* expected) {
  config_status_reset(&gSt);
  TEST_ASSERT_EQUAL(SYS_OK, config_parse_system_for_save(gOut, strlen(gOut), &gBack, &gSt));
  TEST_ASSERT_EQUAL_UINT16_MESSAGE(0, gSt.faultTotal, gSt.faultCount ? gSt.faults[0] : "");
  TEST_ASSERT_FALSE(config_has_faults(&gSt));
  assert_same(expected, &gBack);
}

// Valid for strict parsers (browsers' JSON.parse): no raw byte below 0x20.
static void assert_strict_json(void) {
  for (const char* p = gOut; *p != '\0'; p++) {
    TEST_ASSERT_TRUE_MESSAGE((unsigned char)*p >= 0x20, "raw control character in the reply");
  }
}

static void assert_error(const char* message) {
  JsonDocument d;
  TEST_ASSERT_TRUE(deserializeJson(d, (const char*)gOut) == DeserializationError::Ok);
  TEST_ASSERT_EQUAL_STRING("error", d["status"].as<const char*>());
  TEST_ASSERT_EQUAL_STRING(message, d["message"].as<const char*>());
  TEST_ASSERT_EQUAL(2, d.as<JsonObject>().size());
}

void setUp(void) { config_system_defaults(&gCfg); }
void tearDown(void) {}

// ------------------------------------------------------------------- 200

void test_defaults_reply_is_200_and_saveable(void) {
  TEST_ASSERT_EQUAL(200, get(&gCfg, NULL, gOut, sizeof(gOut)));
  TEST_ASSERT_EQUAL(SYS_OK, gRc);
  TEST_ASSERT_EQUAL_UINT32(0, gRetry);
  assert_save_accepts_reply(&gCfg);
}

void test_reply_has_file_schema_and_passwords(void) {
  get(&gCfg, NULL, gOut, sizeof(gOut));
  JsonDocument d;
  TEST_ASSERT_TRUE(deserializeJson(d, (const char*)gOut) == DeserializationError::Ok);
  JsonObject root = d.as<JsonObject>();
  TEST_ASSERT_EQUAL(6, root.size());
  TEST_ASSERT_TRUE(root["wifi"].is<JsonObject>());
  TEST_ASSERT_TRUE(root["mqtt"].is<JsonObject>());
  TEST_ASSERT_TRUE(root["modbus"].is<JsonObject>());
  TEST_ASSERT_TRUE(root["acquisition"].is<JsonObject>());
  TEST_ASSERT_TRUE(root["publisher"].is<JsonObject>());
  TEST_ASSERT_TRUE(root["portal"].is<JsonObject>());
  TEST_ASSERT_TRUE(root["mqtt"]["port"].is<int>());
  TEST_ASSERT_TRUE(root["mqtt"]["secure"].is<bool>());
  TEST_ASSERT_EQUAL_STRING("SERIAL_8N1", root["modbus"]["serialConfig"].as<const char*>());
  // Not masked yet (ISS-017): the portal shows and sends back what it got.
  TEST_ASSERT_EQUAL_STRING(gCfg.wifi.password, root["wifi"]["password"].as<const char*>());
  TEST_ASSERT_EQUAL_STRING(gCfg.mqtt.password, root["mqtt"]["password"].as<const char*>());
  TEST_ASSERT_EQUAL_STRING(gCfg.portalPassword, root["portal"]["password"].as<const char*>());
}

void test_max_length_values_are_saveable(void) {
  fill_all_strings(&gCfg, 'a');
  strcpy(gCfg.wifi.password, "p\"w\\d/\xc3\xa9 \t end");  // quote, backslash, UTF-8, tab
  widest_numbers(&gCfg);
  TEST_ASSERT_EQUAL(200, get(&gCfg, NULL, gOut, sizeof(gOut)));
  assert_save_accepts_reply(&gCfg);
}

void test_every_serial_mode_is_saveable(void) {
  const config_serial_mode_t modes[] = {CONFIG_SERIAL_8N1, CONFIG_SERIAL_8E1, CONFIG_SERIAL_8O1,
                                        CONFIG_SERIAL_8N2};
  for (size_t i = 0; i < sizeof(modes) / sizeof(modes[0]); i++) {
    gCfg.modbus.serialConfig = modes[i];
    TEST_ASSERT_EQUAL(200, get(&gCfg, NULL, gOut, sizeof(gOut)));
    assert_save_accepts_reply(&gCfg);
  }
}

// Worst case for the buffer: every string at its maximum length made of
// control characters (\u00XX, 6 bytes each), every number at its widest.
void test_worst_case_size_fits_budget(void) {
  widest_numbers(&gCfg);
  gCfg.wifi.autoReconnect = false;  // "false" is the wider boolean
  fill_all_strings(&gCfg, '\x01');
  TEST_ASSERT_EQUAL(200, get(&gCfg, NULL, gOut, sizeof(gOut)));
  size_t len = strlen(gOut);
  char m[48];
  snprintf(m, sizeof(m), "worst case %u bytes", (unsigned)len);
  TEST_MESSAGE(m);
  TEST_ASSERT_LESS_OR_EQUAL(WEB_CONFIG_GET_JSON_MAX_LEN, len);
  assert_strict_json();
  JsonDocument d;
  TEST_ASSERT_TRUE(deserializeJson(d, (const char*)gOut) == DeserializationError::Ok);
  TEST_ASSERT_EQUAL(CONFIG_MQTT_PASS_LEN - 1, strlen(d["mqtt"]["password"].as<const char*>()));
  TEST_ASSERT_EQUAL_STRING(gCfg.mqtt.password, d["mqtt"]["password"].as<const char*>());

  // Quotes escape to 2 bytes only: smaller than the control characters.
  fill_all_strings(&gCfg, '"');
  TEST_ASSERT_EQUAL(200, get(&gCfg, NULL, gOut, sizeof(gOut)));
  TEST_ASSERT_LESS_THAN(len, strlen(gOut));
}

// ArduinoJson writes most control characters raw; the reply escapes them
// (\u00XX) so a browser can parse it, and the save parser reads them back.
void test_control_characters_are_escaped(void) {
  strcpy(gCfg.wifi.password, "a\x01" "b\x1f" "c\td\ne");
  strcpy(gCfg.mqtt.clientId, "\x02");
  TEST_ASSERT_EQUAL(200, get(&gCfg, NULL, gOut, sizeof(gOut)));
  assert_strict_json();
  TEST_ASSERT_NOT_NULL(strstr(gOut, "\"password\":\"a\\u0001b\\u001fc\\td\\ne\""));
  TEST_ASSERT_NOT_NULL(strstr(gOut, "\"clientId\":\"\\u0002\""));
  assert_save_accepts_reply(&gCfg);
}

// The buffer must hold the escaped form: one byte short of it is 500.
void test_escaped_reply_exact_fit(void) {
  strcpy(gCfg.wifi.ssid, "\x01\x01\x01");
  TEST_ASSERT_EQUAL(200, get(&gCfg, NULL, gOut, sizeof(gOut)));
  size_t len = strlen(gOut);
  static char small[WEB_CONFIG_GET_JSON_MAX_LEN + 1];
  TEST_ASSERT_EQUAL(200, get(&gCfg, NULL, small, len + 1));
  TEST_ASSERT_EQUAL_STRING(gOut, small);
  TEST_ASSERT_EQUAL(500, get(&gCfg, NULL, small, len));
  TEST_ASSERT_EQUAL(SYS_ERR_FAIL, gRc);
  TEST_ASSERT_EQUAL(500, get(&gCfg, NULL, small, len - 14));  // raw form would fit here
}

// The running config is read up to each buffer's size even without a NUL.
void test_unterminated_strings_are_bounded(void) {
  memset(gCfg.mqtt.broker, 'b', sizeof(gCfg.mqtt.broker));
  TEST_ASSERT_EQUAL(200, get(&gCfg, NULL, gOut, sizeof(gOut)));
  JsonDocument d;
  TEST_ASSERT_TRUE(deserializeJson(d, (const char*)gOut) == DeserializationError::Ok);
  TEST_ASSERT_EQUAL(sizeof(gCfg.mqtt.broker), strlen(d["mqtt"]["broker"].as<const char*>()));
}

// ---------------------------------------------------------------- errors

void test_null_config_is_503_not_loaded(void) {
  TEST_ASSERT_EQUAL(503, get(NULL, NULL, gOut, sizeof(gOut)));
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_STATE, gRc);
  TEST_ASSERT_EQUAL_UINT32(0, gRetry);
  assert_error("Configuration not loaded");
}

void test_no_memory_is_503_with_retry_after(void) {
  FailingAllocator none(0);
  TEST_ASSERT_EQUAL(503, get(&gCfg, &none, gOut, sizeof(gOut)));
  TEST_ASSERT_EQUAL(SYS_ERR_NO_MEMORY, gRc);
  TEST_ASSERT_EQUAL_UINT32(WEB_CONFIG_API_RETRY_AFTER_S, gRetry);
  assert_error("Not enough memory, try again");
}

// Memory running out at any point while building: always the 503 reply,
// never a 200 with part of the configuration.
void test_no_memory_at_every_allocation_is_503(void) {
  fill_all_strings(&gCfg, 'z');
  int okAt = -1;
  for (int allowed = 0; allowed < 200; allowed++) {
    FailingAllocator alloc(allowed);
    int code = get(&gCfg, &alloc, gOut, sizeof(gOut));
    if (code == 200) {
      okAt = allowed;
      break;
    }
    TEST_ASSERT_EQUAL(503, code);
    TEST_ASSERT_EQUAL(SYS_ERR_NO_MEMORY, gRc);
    TEST_ASSERT_EQUAL_UINT32(WEB_CONFIG_API_RETRY_AFTER_S, gRetry);
    assert_error("Not enough memory, try again");
  }
  TEST_ASSERT_GREATER_THAN(0, okAt);  // some allocation failures were exercised
  assert_save_accepts_reply(&gCfg);
}

void test_buffer_too_small_is_500(void) {
  get(&gCfg, NULL, gOut, sizeof(gOut));
  size_t len = strlen(gOut);

  static char small[WEB_CONFIG_GET_JSON_MAX_LEN + 1];
  TEST_ASSERT_EQUAL(200, get(&gCfg, NULL, small, len + 1));  // exact fit
  TEST_ASSERT_EQUAL_STRING(gOut, small);

  TEST_ASSERT_EQUAL(500, get(&gCfg, NULL, small, len));  // one byte short
  TEST_ASSERT_EQUAL(SYS_ERR_FAIL, gRc);
  TEST_ASSERT_EQUAL_UINT32(0, gRetry);
  memcpy(gOut, small, len);
  gOut[len] = '\0';
  assert_error("Configuration reply too large");
}

void test_error_body_that_does_not_fit_is_empty(void) {
  char tiny[8];
  TEST_ASSERT_EQUAL(500, get(&gCfg, NULL, tiny, sizeof(tiny)));
  TEST_ASSERT_EQUAL_STRING("", tiny);
  TEST_ASSERT_EQUAL(503, get(NULL, NULL, tiny, sizeof(tiny)));
  TEST_ASSERT_EQUAL_STRING("", tiny);
}

void test_null_out_returns_code_only(void) {
  TEST_ASSERT_EQUAL(500, web_config_api_get_reply(&gCfg, NULL, NULL, 0, NULL, NULL));
  TEST_ASSERT_EQUAL(503, web_config_api_get_reply(NULL, NULL, NULL, 0, NULL, NULL));
  TEST_ASSERT_EQUAL(500, web_config_api_get_reply(&gCfg, NULL, gOut, 0, &gRetry, &gRc));
  TEST_ASSERT_EQUAL(SYS_ERR_FAIL, gRc);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_defaults_reply_is_200_and_saveable);
  RUN_TEST(test_reply_has_file_schema_and_passwords);
  RUN_TEST(test_max_length_values_are_saveable);
  RUN_TEST(test_every_serial_mode_is_saveable);
  RUN_TEST(test_worst_case_size_fits_budget);
  RUN_TEST(test_control_characters_are_escaped);
  RUN_TEST(test_escaped_reply_exact_fit);
  RUN_TEST(test_unterminated_strings_are_bounded);
  RUN_TEST(test_null_config_is_503_not_loaded);
  RUN_TEST(test_no_memory_is_503_with_retry_after);
  RUN_TEST(test_no_memory_at_every_allocation_is_503);
  RUN_TEST(test_buffer_too_small_is_500);
  RUN_TEST(test_error_body_that_does_not_fit_is_empty);
  RUN_TEST(test_null_out_returns_code_only);
  return UNITY_END();
}
