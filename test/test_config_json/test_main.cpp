// Host-side tests for config_system_to_json (ISS-029): the running system
// configuration written back in the system_config.json schema, so GET
// /api/config works when no file exists (e.g. after a format).
// Run with:  pio test -e native -f test_config_json

#include <ArduinoJson.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unity.h>

#include "config_json.h"
#include "config_parse.h"

static config_status_t st;
static char text[4096];

void setUp(void) { config_status_reset(&st); }
void tearDown(void) {}

/* ---------------------------------------------------------------- helpers */

static size_t to_text(const config_system_t* cfg) {
  JsonDocument doc;
  TEST_ASSERT_EQUAL(SYS_OK, config_system_to_json(cfg, doc.to<JsonObject>()));
  size_t n = serializeJson(doc, text, sizeof(text));
  TEST_ASSERT_TRUE(n > 0 && n < sizeof(text));
  return n;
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

// Parses text (boot parser) into *out and requires zero faults.
static void parse_clean(size_t len, config_system_t* out) {
  config_status_reset(&st);
  TEST_ASSERT_EQUAL(SYS_OK, config_parse_system(text, len, out, &st));
  TEST_ASSERT_EQUAL_UINT16_MESSAGE(0, st.faultTotal, st.faultCount ? st.faults[0] : "");
  TEST_ASSERT_EQUAL(CONFIG_SOURCE_FILE, st.systemSource);
  TEST_ASSERT_FALSE(config_has_faults(&st));
}

// A config with every field away from its default and boundary values.
static void non_default(config_system_t* c) {
  config_system_defaults(c);
  strcpy(c->wifi.ssid, "12345678901234567890123456789012");  // 32 chars, the maximum
  strcpy(c->wifi.password, "p\"w\\d/\xc3\xa9");               // quote, backslash, UTF-8
  c->wifi.autoReconnect = false;
  c->wifi.reconnectTimeoutMs = 4294967295u;
  strcpy(c->mqtt.broker, "mqtt.example.org");
  c->mqtt.port = 65535;
  strcpy(c->mqtt.username, "");
  strcpy(c->mqtt.password, "");
  strcpy(c->mqtt.clientId, "gw-01");
  c->mqtt.secure = true;
  c->mqtt.cleanSession = true;
  c->mqtt.autoReconnect = false;
  c->mqtt.keepAlive = 0;
  c->modbus.baudrate = 115200;
  c->modbus.serialConfig = CONFIG_SERIAL_8N2;
  c->modbus.txPin = 0;
  c->modbus.rxPin = 255;
  c->modbus.timeoutMs = 1;
  c->scanIntervalMs = 1;
  c->publishIntervalMs = 60000;
  strcpy(c->portalUsername, "operator");
  strcpy(c->portalPassword, "s3cret");
}

static bool read_file(const char* path, char* buf, size_t cap, size_t* len) {
  FILE* f = fopen(path, "rb");
  if (f == NULL) return false;
  *len = fread(buf, 1, cap - 1, f);
  fclose(f);
  buf[*len] = '\0';
  return true;
}

/* ------------------------------------------------------------- round trips */

void test_defaults_round_trip_without_faults(void) {
  config_system_t def, back;
  config_system_defaults(&def);
  size_t n = to_text(&def);
  parse_clean(n, &back);
  assert_same(&def, &back);
}

void test_defaults_json_passes_save_validation(void) {
  config_system_t def, back;
  config_system_defaults(&def);
  size_t n = to_text(&def);
  config_status_reset(&st);
  TEST_ASSERT_EQUAL(SYS_OK, config_parse_system_for_save(text, n, &back, &st));
  TEST_ASSERT_EQUAL_UINT16_MESSAGE(0, st.faultTotal, st.faultCount ? st.faults[0] : "");
}

void test_non_default_round_trip(void) {
  config_system_t cfg, back;
  non_default(&cfg);
  size_t n = to_text(&cfg);
  parse_clean(n, &back);
  assert_same(&cfg, &back);
}

void test_every_serial_mode_round_trips(void) {
  const config_serial_mode_t modes[] = {CONFIG_SERIAL_8N1, CONFIG_SERIAL_8E1, CONFIG_SERIAL_8O1,
                                        CONFIG_SERIAL_8N2};
  const char* names[] = {"\"serialConfig\":\"SERIAL_8N1\"", "\"serialConfig\":\"SERIAL_8E1\"",
                         "\"serialConfig\":\"SERIAL_8O1\"", "\"serialConfig\":\"SERIAL_8N2\""};
  for (size_t i = 0; i < 4; i++) {
    config_system_t cfg, back;
    config_system_defaults(&cfg);
    cfg.modbus.serialConfig = modes[i];
    size_t n = to_text(&cfg);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(text, names[i]), text);
    parse_clean(n, &back);
    TEST_ASSERT_EQUAL(modes[i], back.modbus.serialConfig);
  }
}

void test_serial_mode_name_unknown_is_8n1(void) {
  TEST_ASSERT_EQUAL_STRING("SERIAL_8N1", config_serial_mode_name((config_serial_mode_t)99));
  TEST_ASSERT_EQUAL_STRING("SERIAL_8N2", config_serial_mode_name(CONFIG_SERIAL_8N2));
}

void test_shipped_file_round_trip_is_stable(void) {
  static char file[8192];
  size_t flen = 0;
  bool found = read_file("data/system_config.json", file, sizeof(file), &flen) ||
               read_file("../data/system_config.json", file, sizeof(file), &flen);
  TEST_ASSERT_TRUE_MESSAGE(found, "data/system_config.json not found from the test's cwd");

  config_system_t first, second;
  config_status_reset(&st);
  TEST_ASSERT_EQUAL(SYS_OK, config_parse_system(file, flen, &first, &st));
  TEST_ASSERT_EQUAL_UINT16(0, st.faultTotal);

  size_t n = to_text(&first);
  parse_clean(n, &second);
  assert_same(&first, &second);

  // Same document as the file: same keys, values and types.
  JsonDocument fromFile, fromJson;
  TEST_ASSERT_FALSE(deserializeJson(fromFile, file, flen));
  TEST_ASSERT_FALSE(deserializeJson(fromJson, text, n));
  TEST_ASSERT_TRUE(fromFile.as<JsonVariantConst>() == fromJson.as<JsonVariantConst>());
}

/* ------------------------------------------------------------------ schema */

void test_exact_schema_keys(void) {
  config_system_t def;
  config_system_defaults(&def);
  JsonDocument doc;
  TEST_ASSERT_EQUAL(SYS_OK, config_system_to_json(&def, doc.to<JsonObject>()));
  JsonObjectConst root = doc.as<JsonObjectConst>();
  TEST_ASSERT_EQUAL_size_t(6, root.size());
  TEST_ASSERT_EQUAL_size_t(4, root["wifi"].size());
  TEST_ASSERT_EQUAL_size_t(9, root["mqtt"].size());
  TEST_ASSERT_EQUAL_size_t(5, root["modbus"].size());
  TEST_ASSERT_EQUAL_size_t(1, root["acquisition"].size());
  TEST_ASSERT_EQUAL_size_t(1, root["publisher"].size());
  TEST_ASSERT_EQUAL_size_t(2, root["portal"].size());

  TEST_ASSERT_TRUE(root["wifi"]["ssid"].is<const char*>());
  TEST_ASSERT_TRUE(root["wifi"]["autoReconnect"].is<bool>());
  TEST_ASSERT_TRUE(root["wifi"]["reconnectTimeoutMs"].is<unsigned long>());
  TEST_ASSERT_TRUE(root["mqtt"]["port"].is<int>());
  TEST_ASSERT_TRUE(root["mqtt"]["secure"].is<bool>());
  TEST_ASSERT_TRUE(root["modbus"]["serialConfig"].is<const char*>());
  TEST_ASSERT_TRUE(root["modbus"]["txPin"].is<int>());
  TEST_ASSERT_TRUE(root["acquisition"]["scanIntervalMs"].is<unsigned long>());
  TEST_ASSERT_TRUE(root["publisher"]["publishIntervalMs"].is<unsigned long>());
  TEST_ASSERT_TRUE(root["portal"]["password"].is<const char*>());
}

void test_strings_exact_and_copied(void) {
  config_system_t cfg;
  config_system_defaults(&cfg);
  JsonDocument doc;
  TEST_ASSERT_EQUAL(SYS_OK, config_system_to_json(&cfg, doc.to<JsonObject>()));
  // Changing the source afterwards must not change the document (copied, not
  // linked) and the stored length is the string's, not the buffer's.
  strcpy(cfg.wifi.ssid, "changed");
  strcpy(cfg.portalPassword, "changed");
  size_t n = serializeJson(doc, text, sizeof(text));
  TEST_ASSERT_TRUE(n > 0);
  TEST_ASSERT_NOT_NULL_MESSAGE(strstr(text, "\"ssid\":\"abcd\","), text);
  TEST_ASSERT_NOT_NULL_MESSAGE(strstr(text, "\"password\":\"admin\"}"), text);
  TEST_ASSERT_NULL(strstr(text, "changed"));
  TEST_ASSERT_NULL(strstr(text, "\\u0000"));
}

void test_unterminated_buffer_bounded(void) {
  config_system_t cfg;
  config_system_defaults(&cfg);
  memset(cfg.wifi.ssid, 'x', sizeof(cfg.wifi.ssid));  // no NUL
  JsonDocument doc;
  TEST_ASSERT_EQUAL(SYS_OK, config_system_to_json(&cfg, doc.to<JsonObject>()));
  const char* ssid = doc["wifi"]["ssid"].as<const char*>();
  TEST_ASSERT_NOT_NULL(ssid);
  TEST_ASSERT_EQUAL_size_t(sizeof(cfg.wifi.ssid), strlen(ssid));
}

void test_clears_existing_keys(void) {
  config_system_t def;
  config_system_defaults(&def);
  JsonDocument doc;
  JsonObject obj = doc.to<JsonObject>();
  obj["junk"] = 1;
  TEST_ASSERT_EQUAL(SYS_OK, config_system_to_json(&def, obj));
  TEST_ASSERT_TRUE(doc["junk"].isNull());
  TEST_ASSERT_EQUAL_size_t(6, doc.as<JsonObjectConst>().size());
}

/* ------------------------------------------------------------ bad arguments */

void test_null_arguments(void) {
  config_system_t def;
  config_system_defaults(&def);
  JsonDocument doc;
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, config_system_to_json(NULL, doc.to<JsonObject>()));
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, config_system_to_json(&def, JsonObject()));
}

/* ------------------------------------------------------------ out of memory */

// Fails every allocation after `budget` successful ones.
class BudgetAllocator : public ArduinoJson::Allocator {
 public:
  int budget = 0;
  void* allocate(size_t n) override {
    if (budget <= 0) return nullptr;
    budget--;
    return malloc(n);
  }
  void deallocate(void* p) override { free(p); }
  void* reallocate(void* p, size_t n) override {
    if (budget <= 0) return nullptr;
    budget--;
    return realloc(p, n);
  }
};

void test_no_memory_reported(void) {
  config_system_t def;
  config_system_defaults(&def);
  BudgetAllocator alloc;
  alloc.budget = 0;
  JsonDocument doc(&alloc);
  TEST_ASSERT_EQUAL(SYS_ERR_NO_MEMORY, config_system_to_json(&def, doc.to<JsonObject>()));
}

void test_memory_sweep_ok_or_no_memory(void) {
  config_system_t def;
  config_system_defaults(&def);
  bool sawOk = false;
  for (int budget = 0; budget < 64 && !sawOk; budget++) {
    BudgetAllocator alloc;
    alloc.budget = budget;
    JsonDocument doc(&alloc);
    sys_status_t rc = config_system_to_json(&def, doc.to<JsonObject>());
    TEST_ASSERT_TRUE(rc == SYS_OK || rc == SYS_ERR_NO_MEMORY);
    if (rc == SYS_OK) {
      sawOk = true;
      size_t n = serializeJson(doc, text, sizeof(text));
      config_system_t back;
      parse_clean(n, &back);
      assert_same(&def, &back);
    }
  }
  TEST_ASSERT_TRUE(sawOk);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_defaults_round_trip_without_faults);
  RUN_TEST(test_defaults_json_passes_save_validation);
  RUN_TEST(test_non_default_round_trip);
  RUN_TEST(test_every_serial_mode_round_trips);
  RUN_TEST(test_serial_mode_name_unknown_is_8n1);
  RUN_TEST(test_shipped_file_round_trip_is_stable);
  RUN_TEST(test_exact_schema_keys);
  RUN_TEST(test_strings_exact_and_copied);
  RUN_TEST(test_unterminated_buffer_bounded);
  RUN_TEST(test_clears_existing_keys);
  RUN_TEST(test_null_arguments);
  RUN_TEST(test_no_memory_reported);
  RUN_TEST(test_memory_sweep_ok_or_no_memory);
  return UNITY_END();
}
