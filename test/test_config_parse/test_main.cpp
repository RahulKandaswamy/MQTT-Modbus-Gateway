// Host-side unit tests for config parsing, defaults and validation (ISS-001).
// Run with:  pio test -e native -f test_config_parse

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unity.h>

#include "config_parse.h"

static config_status_t st;
static config_system_t sys;
static config_tag_list_t list;
static int hookCalls;

static char lastHookMsg[CONFIG_FAULT_MSG_LEN];
static void count_hook(const char* msg) {
  hookCalls++;
  strncpy(lastHookMsg, msg, sizeof(lastHookMsg) - 1);
  lastHookMsg[sizeof(lastHookMsg) - 1] = '\0';
}

void setUp(void) {
  config_status_reset(&st);
  memset(&sys, 0, sizeof(sys));
  list.tags = NULL;
  list.count = 0;
  hookCalls = 0;
  config_set_fault_hook(NULL);
  config_set_parse_memory_limit(0);
}

void tearDown(void) { config_tag_list_free(&list); }

static sys_status_t parse_sys(const char* json) {
  return config_parse_system(json, json ? strlen(json) : 0, &sys, &st);
}

static sys_status_t parse_tags(const char* json) {
  return config_parse_tags(json, json ? strlen(json) : 0, &list, &st);
}

static bool fault_contains(const char* needle) {
  for (uint8_t i = 0; i < st.faultCount; i++) {
    if (strstr(st.faults[i], needle) != NULL) return true;
  }
  return false;
}

// Every built-in default, pinned literally (a changed default must fail here).
static void assert_system_defaults(void) {
  TEST_ASSERT_EQUAL_STRING("abcd", sys.wifi.ssid);
  TEST_ASSERT_EQUAL_STRING("", sys.wifi.password);  // open network (ISS-044)
  TEST_ASSERT_TRUE(sys.wifi.autoReconnect);
  TEST_ASSERT_EQUAL_UINT32(20000, sys.wifi.reconnectTimeoutMs);

  TEST_ASSERT_EQUAL_STRING("www.abcd.com", sys.mqtt.broker);
  TEST_ASSERT_EQUAL_UINT16(1883, sys.mqtt.port);
  TEST_ASSERT_EQUAL_STRING("abcd", sys.mqtt.username);
  TEST_ASSERT_EQUAL_STRING("1234", sys.mqtt.password);
  TEST_ASSERT_EQUAL_STRING("abcd", sys.mqtt.clientId);
  TEST_ASSERT_FALSE(sys.mqtt.secure);
  TEST_ASSERT_TRUE(sys.mqtt.cleanSession);  // ignored, always clean (ADR 0019)
  TEST_ASSERT_TRUE(sys.mqtt.autoReconnect);
  TEST_ASSERT_EQUAL_UINT16(120, sys.mqtt.keepAlive);

  TEST_ASSERT_EQUAL_UINT32(9600, sys.modbus.baudrate);
  TEST_ASSERT_EQUAL(CONFIG_SERIAL_8N1, sys.modbus.serialConfig);
  TEST_ASSERT_EQUAL_UINT8(17, sys.modbus.txPin);
  TEST_ASSERT_EQUAL_UINT8(18, sys.modbus.rxPin);
  TEST_ASSERT_EQUAL_UINT16(2000, sys.modbus.timeoutMs);

  TEST_ASSERT_EQUAL_UINT32(10000, sys.scanIntervalMs);
  TEST_ASSERT_EQUAL_UINT32(20000, sys.publishIntervalMs);

  TEST_ASSERT_EQUAL_STRING("admin", sys.portalUsername);
  TEST_ASSERT_EQUAL_STRING("admin", sys.portalPassword);
}

// Reads a repository file (native tests run with cwd = project root).
static char fileBuf[16384];
static size_t read_repo_file(const char* path) {
  FILE* f = fopen(path, "rb");
  if (f == NULL) {
    char msg[96];
    snprintf(msg, sizeof(msg), "cannot open %s (cwd must be the project root)", path);
    TEST_FAIL_MESSAGE(msg);
  }
  size_t n = fread(fileBuf, 1, sizeof(fileBuf) - 1, f);
  int more = fgetc(f);
  fclose(f);
  TEST_ASSERT_TRUE_MESSAGE(more == EOF, "repo file larger than the test buffer");
  fileBuf[n] = '\0';
  return n;
}

// A fully valid Modbus tag; tests derive bad variants from it.
#define TAG_OK(id, topic)                                                    \
  "{\"tagId\":" #id ",\"name\":\"N" #id "\",\"unit\":\"U\",\"topic\":\"" topic \
  "\",\"topicType\":\"PUBLISH\",\"source\":\"MODBUS\",\"access\":\"READ_ONLY\"," \
  "\"dataType\":\"TAG_UINT16\",\"modbus\":{\"slaveId\":2,\"address\":12,"    \
  "\"quantity\":1,\"functionCode\":3,\"wordOrder\":\"WORD_CDAB\"}}"

// ------------------------------------------------------------ system: file level

void test_system_null_uses_defaults(void) {
  TEST_ASSERT_EQUAL(SYS_OK, parse_sys(NULL));
  assert_system_defaults();
  TEST_ASSERT_EQUAL(CONFIG_SOURCE_DEFAULTS, st.systemSource);
  TEST_ASSERT_EQUAL_UINT16(1, st.faultTotal);
  TEST_ASSERT_TRUE(fault_contains("missing or empty"));
}

void test_system_empty_string_uses_defaults(void) {
  TEST_ASSERT_EQUAL(SYS_OK, parse_sys(""));
  assert_system_defaults();
  TEST_ASSERT_EQUAL(CONFIG_SOURCE_DEFAULTS, st.systemSource);
  TEST_ASSERT_EQUAL_UINT16(1, st.faultTotal);
}

void test_system_corrupt_json_uses_defaults(void) {
  TEST_ASSERT_EQUAL(SYS_OK, parse_sys("{\"wifi\": {\"ssid\": \"x\""));
  assert_system_defaults();
  TEST_ASSERT_EQUAL(CONFIG_SOURCE_DEFAULTS, st.systemSource);
  TEST_ASSERT_EQUAL_UINT16(1, st.faultTotal);
  // Longest error name: the full message must still fit untruncated.
  TEST_ASSERT_EQUAL_STRING("system_config.json: bad JSON (IncompleteInput), defaults used",
                           st.faults[0]);
}

void test_system_root_array_uses_defaults(void) {
  TEST_ASSERT_EQUAL(SYS_OK, parse_sys("[1,2]"));
  assert_system_defaults();
  TEST_ASSERT_EQUAL(CONFIG_SOURCE_DEFAULTS, st.systemSource);
  TEST_ASSERT_TRUE(fault_contains("root not an object"));
}

void test_system_defaults_values(void) {
  config_system_defaults(&sys);
  assert_system_defaults();
}

void test_system_not_enough_memory_to_parse_uses_defaults(void) {
  config_set_parse_memory_limit(1);  // every JSON allocation fails
  TEST_ASSERT_EQUAL(SYS_OK, parse_sys("{\"mqtt\":{\"broker\":\"b\",\"port\":1}}"));
  assert_system_defaults();
  TEST_ASSERT_EQUAL(CONFIG_SOURCE_DEFAULTS, st.systemSource);
  TEST_ASSERT_EQUAL_UINT16(1, st.faultTotal);
  TEST_ASSERT_EQUAL_STRING("system_config.json: not enough memory to parse, defaults used",
                           st.faults[0]);
  TEST_ASSERT_TRUE(st.noMemory);  // a real allocation failure
}

// ArduinoJson reports NoMemory for a string longer than 65535 chars without
// any allocation failing: that is content that can never be parsed, not a
// memory shortage (review of aa4bfcd).
static char* overlong_json(const char* head, const char* tail) {
  size_t h = strlen(head), t = strlen(tail), n = 65536;
  char* buf = (char*)malloc(h + n + t + 1);
  TEST_ASSERT_NOT_NULL(buf);
  memcpy(buf, head, h);
  memset(buf + h, 'x', n);
  memcpy(buf + h + n, tail, t + 1);
  return buf;
}

void test_system_overlong_string_is_content_fault_not_memory(void) {
  char* json = overlong_json("{\"wifi\":{\"ssid\":\"", "\"}}");
  TEST_ASSERT_EQUAL(SYS_OK, parse_sys(json));
  free(json);
  assert_system_defaults();
  TEST_ASSERT_EQUAL(CONFIG_SOURCE_DEFAULTS, st.systemSource);
  TEST_ASSERT_FALSE(st.noMemory);
  TEST_ASSERT_EQUAL_UINT16(1, st.faultTotal);
  TEST_ASSERT_EQUAL_STRING("system_config.json: string or document too big, defaults used",
                           st.faults[0]);
}

void test_system_overlong_string_with_memory_limit_is_still_content(void) {
  char* json = overlong_json("{\"wifi\":{\"ssid\":\"", "\"}}");
  config_set_parse_memory_limit(1024u * 1024u);  // plenty: the limit is not the cause
  TEST_ASSERT_EQUAL(SYS_OK, config_parse_system_for_save(json, strlen(json), &sys, &st));
  free(json);
  TEST_ASSERT_FALSE(st.noMemory);
  TEST_ASSERT_EQUAL(CONFIG_SOURCE_DEFAULTS, st.systemSource);
}

void test_tags_overlong_string_is_content_fault_not_memory(void) {
  char* json = overlong_json("[{\"tagId\":1,\"topic\":\"t\",\"name\":\"",
                             "\",\"dataType\":\"TAG_UINT16\",\"modbus\":{}}]");
  TEST_ASSERT_EQUAL(SYS_OK, parse_tags(json));
  free(json);
  TEST_ASSERT_EQUAL_UINT16(0, list.count);
  TEST_ASSERT_EQUAL(CONFIG_SOURCE_DEFAULTS, st.tagsSource);
  TEST_ASSERT_FALSE(st.noMemory);
  TEST_ASSERT_EQUAL_STRING("tag_config.json: string or document too big, 0 tags", st.faults[0]);
}

// After a real failure, the next parse starts with a clean allocator flag.
void test_memory_failure_flag_is_reset_per_parse(void) {
  config_set_parse_memory_limit(1);
  (void)parse_sys("{\"mqtt\":{\"broker\":\"b\"}}");
  TEST_ASSERT_TRUE(st.noMemory);
  config_set_parse_memory_limit(0);
  config_status_reset(&st);
  char* json = overlong_json("{\"wifi\":{\"ssid\":\"", "\"}}");
  (void)parse_sys(json);
  free(json);
  TEST_ASSERT_FALSE(st.noMemory);
  config_status_reset(&st);
  TEST_ASSERT_EQUAL(SYS_OK, parse_sys("{\"mqtt\":{\"broker\":\"b\"}}"));
  TEST_ASSERT_EQUAL_UINT16(0, st.faultTotal);
}

void test_system_generous_memory_limit_still_parses(void) {
  config_set_parse_memory_limit(64 * 1024);
  TEST_ASSERT_EQUAL(SYS_OK, parse_sys("{\"mqtt\":{\"broker\":\"b\",\"port\":1}}"));
  TEST_ASSERT_EQUAL(CONFIG_SOURCE_FILE, st.systemSource);
  TEST_ASSERT_EQUAL_STRING("b", sys.mqtt.broker);
  TEST_ASSERT_EQUAL_UINT16(0, st.faultTotal);
}

void test_system_fallback_one_fault_with_reason(void) {
  sys.mqtt.port = 1;  // garbage that must be replaced
  config_system_fallback(&sys, &st, "larger than 16384 bytes");
  assert_system_defaults();
  TEST_ASSERT_EQUAL(CONFIG_SOURCE_DEFAULTS, st.systemSource);
  TEST_ASSERT_EQUAL_UINT16(1, st.faultTotal);
  TEST_ASSERT_EQUAL_STRING("system_config.json: larger than 16384 bytes, defaults used",
                           st.faults[0]);
}

void test_system_shipped_file_parses_without_faults(void) {
  size_t n = read_repo_file("data/system_config.json");
  TEST_ASSERT_EQUAL(SYS_OK, config_parse_system(fileBuf, n, &sys, &st));
  TEST_ASSERT_EQUAL(CONFIG_SOURCE_FILE, st.systemSource);
  TEST_ASSERT_EQUAL_UINT16(0, st.faultTotal);
  TEST_ASSERT_EQUAL_STRING("your_ssid", sys.wifi.ssid);
  TEST_ASSERT_EQUAL_UINT16(1883, sys.mqtt.port);
  TEST_ASSERT_EQUAL(CONFIG_SERIAL_8N1, sys.modbus.serialConfig);
  // ADR 0019: the connection is always clean; the shipped file must not make
  // every default boot log the "cleanSession false ignored" warning.
  TEST_ASSERT_TRUE(sys.mqtt.cleanSession);
}

// mqtt.cleanSession: default true (ADR 0019), but an explicit false from an
// existing file or the portal is still parsed without a fault.
void test_system_clean_session_default_true(void) {
  TEST_ASSERT_EQUAL(SYS_OK, parse_sys("{\"mqtt\":{\"broker\":\"b\"}}"));
  TEST_ASSERT_TRUE(sys.mqtt.cleanSession);
  TEST_ASSERT_EQUAL_UINT16(0, st.faultTotal);
}

void test_system_clean_session_false_still_parsed(void) {
  TEST_ASSERT_EQUAL(SYS_OK, parse_sys("{\"mqtt\":{\"cleanSession\":false}}"));
  TEST_ASSERT_FALSE(sys.mqtt.cleanSession);
  TEST_ASSERT_EQUAL_UINT16(0, st.faultTotal);
}

// ------------------------------------------------------------ system: content

static const char* FULL_SYSTEM =
    "{\"wifi\":{\"ssid\":\"plant\",\"password\":\"wpass-123\",\"autoReconnect\":false,"
    "\"reconnectTimeoutMs\":5000},"
    "\"mqtt\":{\"broker\":\"10.0.0.2\",\"port\":8883,\"username\":\"u\",\"password\":\"p\","
    "\"clientId\":\"gw1\",\"secure\":true,\"cleanSession\":true,\"autoReconnect\":false,"
    "\"keepAlive\":30},"
    "\"modbus\":{\"baudrate\":19200,\"serialConfig\":\"SERIAL_8E1\",\"txPin\":5,"
    "\"rxPin\":6,\"timeoutMs\":500},"
    "\"acquisition\":{\"scanIntervalMs\":1000},"
    "\"publisher\":{\"publishIntervalMs\":3000},"
    "\"portal\":{\"username\":\"op\",\"password\":\"secret\"}}";

void test_system_valid_full_file(void) {
  TEST_ASSERT_EQUAL(SYS_OK, parse_sys(FULL_SYSTEM));
  TEST_ASSERT_EQUAL(CONFIG_SOURCE_FILE, st.systemSource);
  TEST_ASSERT_EQUAL_UINT16(0, st.faultTotal);
  TEST_ASSERT_EQUAL_STRING("plant", sys.wifi.ssid);
  TEST_ASSERT_EQUAL_STRING("wpass-123", sys.wifi.password);
  TEST_ASSERT_FALSE(sys.wifi.autoReconnect);
  TEST_ASSERT_EQUAL_UINT32(5000, sys.wifi.reconnectTimeoutMs);
  TEST_ASSERT_EQUAL_STRING("10.0.0.2", sys.mqtt.broker);
  TEST_ASSERT_EQUAL_UINT16(8883, sys.mqtt.port);
  TEST_ASSERT_EQUAL_STRING("u", sys.mqtt.username);
  TEST_ASSERT_EQUAL_STRING("p", sys.mqtt.password);
  TEST_ASSERT_EQUAL_STRING("gw1", sys.mqtt.clientId);
  TEST_ASSERT_TRUE(sys.mqtt.secure);
  TEST_ASSERT_TRUE(sys.mqtt.cleanSession);
  TEST_ASSERT_FALSE(sys.mqtt.autoReconnect);
  TEST_ASSERT_EQUAL_UINT16(30, sys.mqtt.keepAlive);
  TEST_ASSERT_EQUAL_UINT32(19200, sys.modbus.baudrate);
  TEST_ASSERT_EQUAL(CONFIG_SERIAL_8E1, sys.modbus.serialConfig);
  TEST_ASSERT_EQUAL_UINT8(5, sys.modbus.txPin);
  TEST_ASSERT_EQUAL_UINT8(6, sys.modbus.rxPin);
  TEST_ASSERT_EQUAL_UINT16(500, sys.modbus.timeoutMs);
  TEST_ASSERT_EQUAL_UINT32(1000, sys.scanIntervalMs);
  TEST_ASSERT_EQUAL_UINT32(3000, sys.publishIntervalMs);
  TEST_ASSERT_EQUAL_STRING("op", sys.portalUsername);
  TEST_ASSERT_EQUAL_STRING("secret", sys.portalPassword);
  TEST_ASSERT_FALSE(config_has_faults(&st));
}

void test_system_empty_object_uses_defaults_without_faults(void) {
  TEST_ASSERT_EQUAL(SYS_OK, parse_sys("{}"));
  TEST_ASSERT_EQUAL(CONFIG_SOURCE_FILE, st.systemSource);
  TEST_ASSERT_EQUAL_UINT16(0, st.faultTotal);
  assert_system_defaults();
}

// ------------------------------------------- system: portal credentials (ISS-030)
// Empty credentials disable PsychicHttp's authentication, so the parser never
// hands them out: both fall back to admin/admin (the documented recovery
// login; a mixed pair would be a login nobody knows) with one fault.

static sys_status_t parse_portal(const char* portalObject) {
  static char buf[256];
  snprintf(buf, sizeof(buf), "{\"wifi\":{\"ssid\":\"plant\"},\"portal\":%s}", portalObject);
  return parse_sys(buf);
}

static void assert_portal_reset(const char* fault) {
  TEST_ASSERT_EQUAL(CONFIG_SOURCE_FILE, st.systemSource);
  TEST_ASSERT_EQUAL_STRING("admin", sys.portalUsername);
  TEST_ASSERT_EQUAL_STRING("admin", sys.portalPassword);
  TEST_ASSERT_EQUAL_STRING("plant", sys.wifi.ssid);  // rest of the file still used
  TEST_ASSERT_EQUAL_UINT16(1, st.faultTotal);
  TEST_ASSERT_EQUAL_UINT8(1, st.faultCount);
  TEST_ASSERT_EQUAL_STRING(fault, st.faults[0]);
  TEST_ASSERT_TRUE(config_has_faults(&st));
}

void test_system_portal_empty_password_resets_credentials(void) {
  TEST_ASSERT_EQUAL(SYS_OK, parse_portal("{\"username\":\"op\",\"password\":\"\"}"));
  assert_portal_reset("system: portal.password empty, defaults used");
}

void test_system_portal_empty_username_resets_credentials(void) {
  TEST_ASSERT_EQUAL(SYS_OK, parse_portal("{\"username\":\"\",\"password\":\"secret\"}"));
  assert_portal_reset("system: portal.username empty, defaults used");
}

void test_system_portal_both_empty_one_fault(void) {
  TEST_ASSERT_EQUAL(SYS_OK, parse_portal("{\"username\":\"\",\"password\":\"\"}"));
  assert_portal_reset("system: portal credentials empty, defaults used");
}

void test_system_portal_empty_password_only_field_keeps_default_username(void) {
  TEST_ASSERT_EQUAL(SYS_OK, parse_portal("{\"password\":\"\"}"));
  assert_portal_reset("system: portal.password empty, defaults used");
}

void test_system_portal_fault_reaches_hook_without_values(void) {
  config_set_fault_hook(count_hook);
  TEST_ASSERT_EQUAL(SYS_OK, parse_portal("{\"username\":\"opsecret\",\"password\":\"\"}"));
  TEST_ASSERT_EQUAL(1, hookCalls);
  TEST_ASSERT_EQUAL_STRING("system: portal.password empty, defaults used", lastHookMsg);
  TEST_ASSERT_NULL(strstr(lastHookMsg, "opsecret"));
}

void test_system_portal_valid_credentials_kept_without_fault(void) {
  TEST_ASSERT_EQUAL(SYS_OK, parse_portal("{\"username\":\"op\",\"password\":\"secret\"}"));
  TEST_ASSERT_EQUAL_STRING("op", sys.portalUsername);
  TEST_ASSERT_EQUAL_STRING("secret", sys.portalPassword);
  TEST_ASSERT_EQUAL_UINT16(0, st.faultTotal);
  TEST_ASSERT_FALSE(config_has_faults(&st));
}

void test_system_portal_missing_fields_keep_defaults_silently(void) {
  TEST_ASSERT_EQUAL(SYS_OK, parse_portal("{}"));
  TEST_ASSERT_EQUAL_STRING("admin", sys.portalUsername);
  TEST_ASSERT_EQUAL_STRING("admin", sys.portalPassword);
  TEST_ASSERT_EQUAL_UINT16(0, st.faultTotal);
}

// Only "" disables the library's authentication; whitespace is a (weak) but
// working credential and is kept as configured.
void test_system_portal_whitespace_password_is_kept(void) {
  TEST_ASSERT_EQUAL(SYS_OK, parse_portal("{\"username\":\"op\",\"password\":\" \"}"));
  TEST_ASSERT_EQUAL_STRING("op", sys.portalUsername);
  TEST_ASSERT_EQUAL_STRING(" ", sys.portalPassword);
  TEST_ASSERT_EQUAL_UINT16(0, st.faultTotal);
}

// A wrong type or an over-long value already keeps the default with its own
// fault; the default is non-empty, so no second (credentials) fault.
void test_system_portal_wrong_type_password_single_fault(void) {
  TEST_ASSERT_EQUAL(SYS_OK, parse_portal("{\"username\":\"op\",\"password\":5}"));
  TEST_ASSERT_EQUAL_STRING("op", sys.portalUsername);
  TEST_ASSERT_EQUAL_STRING("admin", sys.portalPassword);
  TEST_ASSERT_EQUAL_UINT16(1, st.faultTotal);
  TEST_ASSERT_EQUAL_STRING("system: portal.password wrong type, default used", st.faults[0]);
}

// Too-long username (default kept, own fault) plus empty password: the pair
// is reset and each problem is reported once.
void test_system_portal_too_long_username_and_empty_password_two_faults(void) {
  char portal[128];
  char user[CONFIG_PORTAL_USER_LEN + 1];
  memset(user, 'u', CONFIG_PORTAL_USER_LEN);  // strlen == cap: one too long
  user[CONFIG_PORTAL_USER_LEN] = '\0';
  snprintf(portal, sizeof(portal), "{\"username\":\"%s\",\"password\":\"\"}", user);
  TEST_ASSERT_EQUAL(SYS_OK, parse_portal(portal));
  TEST_ASSERT_EQUAL_STRING("admin", sys.portalUsername);
  TEST_ASSERT_EQUAL_STRING("admin", sys.portalPassword);
  TEST_ASSERT_EQUAL_UINT16(2, st.faultTotal);
  TEST_ASSERT_EQUAL_STRING("system: portal.username too long, default used", st.faults[0]);
  TEST_ASSERT_EQUAL_STRING("system: portal.password empty, defaults used", st.faults[1]);
}

// Save path: the required-field check already rejects "" with its own fault;
// the credential reset must not add a second fault for the same field.
static const char* const kSaveFullEmptyPassword =
    "{\"wifi\":{\"ssid\":\"plant\"},\"mqtt\":{\"broker\":\"b\",\"port\":1883},"
    "\"modbus\":{},\"acquisition\":{},\"publisher\":{},"
    "\"portal\":{\"username\":\"op\",\"password\":\"\"}}";

void test_system_for_save_empty_password_rejected_with_one_fault(void) {
  TEST_ASSERT_EQUAL(SYS_OK, config_parse_system_for_save(kSaveFullEmptyPassword,
                                                         strlen(kSaveFullEmptyPassword), &sys,
                                                         &st));
  TEST_ASSERT_EQUAL_UINT16(1, st.faultTotal);
  TEST_ASSERT_EQUAL_STRING("system: portal.password empty", st.faults[0]);
  TEST_ASSERT_TRUE(config_has_faults(&st));
  // The parsed result never carries empty credentials either.
  TEST_ASSERT_EQUAL_STRING("admin", sys.portalUsername);
  TEST_ASSERT_EQUAL_STRING("admin", sys.portalPassword);
}

void test_system_for_save_both_empty_rejected_per_field(void) {
  const char* text =
      "{\"wifi\":{\"ssid\":\"plant\"},\"mqtt\":{\"broker\":\"b\",\"port\":1883},"
      "\"modbus\":{},\"acquisition\":{},\"publisher\":{},"
      "\"portal\":{\"username\":\"\",\"password\":\"\"}}";
  TEST_ASSERT_EQUAL(SYS_OK, config_parse_system_for_save(text, strlen(text), &sys, &st));
  TEST_ASSERT_EQUAL_UINT16(2, st.faultTotal);
  TEST_ASSERT_EQUAL_STRING("system: portal.username empty", st.faults[0]);
  TEST_ASSERT_EQUAL_STRING("system: portal.password empty", st.faults[1]);
}

void test_system_field_wrong_type_defaults_that_field(void) {
  TEST_ASSERT_EQUAL(SYS_OK,
                    parse_sys("{\"mqtt\":{\"port\":\"8883\",\"broker\":\"b\"},"
                              "\"modbus\":{\"baudrate\":19200}}"));
  TEST_ASSERT_EQUAL(CONFIG_SOURCE_FILE, st.systemSource);
  TEST_ASSERT_EQUAL_UINT16(1883, sys.mqtt.port);
  TEST_ASSERT_EQUAL_STRING("b", sys.mqtt.broker);      // rest of the file still used
  TEST_ASSERT_EQUAL_UINT32(19200, sys.modbus.baudrate);
  TEST_ASSERT_EQUAL_UINT16(1, st.faultTotal);
  TEST_ASSERT_TRUE(fault_contains("mqtt.port wrong type"));
}

void test_system_bool_wrong_type(void) {
  parse_sys("{\"mqtt\":{\"secure\":1}}");
  TEST_ASSERT_FALSE(sys.mqtt.secure);
  TEST_ASSERT_TRUE(fault_contains("mqtt.secure wrong type"));
}

void test_system_port_zero_out_of_range(void) {
  parse_sys("{\"mqtt\":{\"port\":0,\"keepAlive\":60}}");
  TEST_ASSERT_EQUAL_UINT16(1883, sys.mqtt.port);
  TEST_ASSERT_EQUAL_UINT16(60, sys.mqtt.keepAlive);
  TEST_ASSERT_EQUAL_UINT16(1, st.faultTotal);
  TEST_ASSERT_TRUE(fault_contains("mqtt.port out of range"));
}

void test_system_port_above_65535_out_of_range(void) {
  parse_sys("{\"mqtt\":{\"port\":65536}}");
  TEST_ASSERT_EQUAL_UINT16(1883, sys.mqtt.port);
  TEST_ASSERT_TRUE(fault_contains("mqtt.port out of range"));
}

void test_system_port_65535_accepted(void) {
  parse_sys("{\"mqtt\":{\"port\":65535}}");
  TEST_ASSERT_EQUAL_UINT16(65535, sys.mqtt.port);
  TEST_ASSERT_EQUAL_UINT16(0, st.faultTotal);
}

void test_system_negative_and_fractional_out_of_range(void) {
  parse_sys("{\"modbus\":{\"baudrate\":-9600,\"timeoutMs\":1.5}}");
  TEST_ASSERT_EQUAL_UINT32(9600, sys.modbus.baudrate);
  TEST_ASSERT_EQUAL_UINT16(2000, sys.modbus.timeoutMs);
  TEST_ASSERT_EQUAL_UINT16(2, st.faultTotal);
}

void test_system_zero_values_rejected(void) {
  parse_sys("{\"modbus\":{\"baudrate\":0,\"timeoutMs\":0},"
            "\"acquisition\":{\"scanIntervalMs\":0},"
            "\"publisher\":{\"publishIntervalMs\":0},"
            "\"wifi\":{\"reconnectTimeoutMs\":0}}");
  TEST_ASSERT_EQUAL_UINT32(9600, sys.modbus.baudrate);
  TEST_ASSERT_EQUAL_UINT16(2000, sys.modbus.timeoutMs);
  TEST_ASSERT_EQUAL_UINT32(10000, sys.scanIntervalMs);
  TEST_ASSERT_EQUAL_UINT32(20000, sys.publishIntervalMs);
  TEST_ASSERT_EQUAL_UINT32(20000, sys.wifi.reconnectTimeoutMs);
  TEST_ASSERT_EQUAL_UINT16(5, st.faultTotal);
  TEST_ASSERT_TRUE(fault_contains("publisher.publishIntervalMs out of range"));
}

void test_system_timeout_above_uint16_rejected(void) {
  parse_sys("{\"modbus\":{\"timeoutMs\":70000,\"txPin\":256}}");
  TEST_ASSERT_EQUAL_UINT16(2000, sys.modbus.timeoutMs);
  TEST_ASSERT_EQUAL_UINT8(17, sys.modbus.txPin);
  TEST_ASSERT_EQUAL_UINT16(2, st.faultTotal);
}

void test_system_serial_modes(void) {
  parse_sys("{\"modbus\":{\"serialConfig\":\"SERIAL_8O1\"}}");
  TEST_ASSERT_EQUAL(CONFIG_SERIAL_8O1, sys.modbus.serialConfig);
  setUp();
  parse_sys("{\"modbus\":{\"serialConfig\":\"SERIAL_8N1\"}}");
  TEST_ASSERT_EQUAL(CONFIG_SERIAL_8N1, sys.modbus.serialConfig);
  TEST_ASSERT_EQUAL_UINT16(0, st.faultTotal);
}

void test_system_unknown_serial_defaults(void) {
  parse_sys("{\"modbus\":{\"serialConfig\":\"SERIAL_7E2\"}}");
  TEST_ASSERT_EQUAL(CONFIG_SERIAL_8N1, sys.modbus.serialConfig);
  TEST_ASSERT_TRUE(fault_contains("modbus.serialConfig unknown value"));
}

void test_system_section_not_object(void) {
  parse_sys("{\"mqtt\":5,\"wifi\":{\"ssid\":\"s\"}}");
  TEST_ASSERT_EQUAL(CONFIG_SOURCE_FILE, st.systemSource);
  TEST_ASSERT_EQUAL_STRING("www.abcd.com", sys.mqtt.broker);
  TEST_ASSERT_EQUAL_STRING("s", sys.wifi.ssid);
  TEST_ASSERT_TRUE(fault_contains("mqtt not an object"));
}

void test_system_string_too_long_defaults_and_hides_value(void) {
  // 33-char SSID (max 32) and a password longer than its buffer.
  char json[400];
  snprintf(json, sizeof(json),
           "{\"wifi\":{\"ssid\":\"%s\",\"password\":\"%s\"}}",
           "SSIDSSIDSSIDSSIDSSIDSSIDSSIDSSIDX",
           "TOPSECRETTOPSECRETTOPSECRETTOPSECRETTOPSECRETTOPSECRETTOPSECRETXX");
  parse_sys(json);
  TEST_ASSERT_EQUAL_STRING("abcd", sys.wifi.ssid);
  TEST_ASSERT_EQUAL_STRING("", sys.wifi.password);
  TEST_ASSERT_EQUAL_UINT16(2, st.faultTotal);
  TEST_ASSERT_TRUE(fault_contains("wifi.password too long"));
  TEST_ASSERT_FALSE(fault_contains("TOPSECRET"));
}

void test_system_ssid_max_length_accepted(void) {
  parse_sys("{\"wifi\":{\"ssid\":\"SSIDSSIDSSIDSSIDSSIDSSIDSSIDSSID\"}}");
  TEST_ASSERT_EQUAL_STRING("SSIDSSIDSSIDSSIDSSIDSSIDSSIDSSID", sys.wifi.ssid);
  TEST_ASSERT_EQUAL_UINT16(0, st.faultTotal);
}

// ------------------------------------------------- system: Wi-Fi (ISS-044)
// An explicit empty SSID leaves the station off (hotspot only): kept as ""
// and reported. A WPA2 password needs 8..63 characters (64 = hex PSK); 1..7
// make WiFi.begin() fail at every retry: kept and reported on boot, rejected
// on save. "" = open network.

static const char kSsidOffFault[] = "system: wifi.ssid empty: Wi-Fi station off, hotspot only";
static const char kWifiPassFault[] =
    "system: wifi.password must be empty (open) or 8-64 characters";

static sys_status_t parse_wifi(const char* wifiObject) {
  static char buf[256];
  snprintf(buf, sizeof(buf),
           "{\"wifi\":%s,\"mqtt\":{\"broker\":\"b\"},\"portal\":{\"username\":\"op\","
           "\"password\":\"pw\"}}",
           wifiObject);
  return parse_sys(buf);
}

// A complete file as a save needs it, with the given wifi object.
static sys_status_t parse_wifi_for_save(const char* wifiObject) {
  static char buf[320];
  snprintf(buf, sizeof(buf),
           "{\"wifi\":%s,\"mqtt\":{\"broker\":\"b\",\"port\":1883},\"modbus\":{},"
           "\"acquisition\":{},\"publisher\":{},"
           "\"portal\":{\"username\":\"op\",\"password\":\"pw\"}}",
           wifiObject);
  return config_parse_system_for_save(buf, strlen(buf), &sys, &st);
}

static void assert_one_fault(const char* exact) {
  TEST_ASSERT_EQUAL_UINT16(1, st.faultTotal);
  TEST_ASSERT_EQUAL_UINT8(1, st.faultCount);
  TEST_ASSERT_EQUAL_STRING(exact, st.faults[0]);
  TEST_ASSERT_TRUE(config_has_faults(&st));
}

static void assert_no_fault(void) {
  TEST_ASSERT_EQUAL_UINT16_MESSAGE(0, st.faultTotal, st.faultCount ? st.faults[0] : "");
  TEST_ASSERT_FALSE(config_has_faults(&st));
}

void test_system_wifi_fault_texts_fit_unchanged(void) {
  // Longer than CONFIG_FAULT_MSG_LEN - 1 would be cut in the status.
  TEST_ASSERT_TRUE(strlen(kSsidOffFault) < CONFIG_FAULT_MSG_LEN);
  TEST_ASSERT_TRUE(strlen(kWifiPassFault) < CONFIG_FAULT_MSG_LEN);
}

void test_system_wifi_empty_ssid_kept_with_fault(void) {
  TEST_ASSERT_EQUAL(SYS_OK, parse_wifi("{\"ssid\":\"\",\"password\":\"wifi-pass\"}"));
  TEST_ASSERT_EQUAL(CONFIG_SOURCE_FILE, st.systemSource);
  TEST_ASSERT_EQUAL_STRING("", sys.wifi.ssid);  // not the default "abcd": station off
  TEST_ASSERT_EQUAL_STRING("wifi-pass", sys.wifi.password);
  TEST_ASSERT_EQUAL_STRING("b", sys.mqtt.broker);  // rest of the file still used
  assert_one_fault(kSsidOffFault);
}

void test_system_wifi_empty_ssid_fault_reaches_hook(void) {
  config_set_fault_hook(count_hook);
  parse_wifi("{\"ssid\":\"\"}");
  TEST_ASSERT_EQUAL(1, hookCalls);
  TEST_ASSERT_EQUAL_STRING(kSsidOffFault, lastHookMsg);
}

// Today's behaviour kept: a missing key is the default SSID, no fault.
void test_system_wifi_missing_ssid_keeps_default_without_fault(void) {
  TEST_ASSERT_EQUAL(SYS_OK, parse_wifi("{\"password\":\"wifi-pass\"}"));
  TEST_ASSERT_EQUAL_STRING("abcd", sys.wifi.ssid);
  assert_no_fault();
}

void test_system_wifi_space_ssid_is_not_empty(void) {
  parse_wifi("{\"ssid\":\" \"}");
  TEST_ASSERT_EQUAL_STRING(" ", sys.wifi.ssid);
  assert_no_fault();
}

// Wrong type / too long: the field default as before, no station-off fault.
void test_system_wifi_ssid_wrong_type_no_station_off_fault(void) {
  parse_wifi("{\"ssid\":7}");
  TEST_ASSERT_EQUAL_STRING("abcd", sys.wifi.ssid);
  assert_one_fault("system: wifi.ssid wrong type, default used");
}

void test_system_wifi_open_network_empty_password_valid(void) {
  parse_wifi("{\"ssid\":\"plant\",\"password\":\"\"}");
  TEST_ASSERT_EQUAL_STRING("", sys.wifi.password);
  assert_no_fault();
}

void test_system_wifi_password_one_char_kept_with_fault(void) {
  parse_wifi("{\"ssid\":\"plant\",\"password\":\"x\"}");
  TEST_ASSERT_EQUAL_STRING("x", sys.wifi.password);
  TEST_ASSERT_EQUAL_STRING("plant", sys.wifi.ssid);
  assert_one_fault(kWifiPassFault);
}

void test_system_wifi_password_seven_chars_kept_with_fault(void) {
  parse_wifi("{\"ssid\":\"plant\",\"password\":\"1234567\"}");
  TEST_ASSERT_EQUAL_STRING("1234567", sys.wifi.password);
  assert_one_fault(kWifiPassFault);
  TEST_ASSERT_FALSE(fault_contains("1234567"));  // never the value
}

void test_system_wifi_password_eight_chars_valid(void) {
  parse_wifi("{\"ssid\":\"plant\",\"password\":\"12345678\"}");
  TEST_ASSERT_EQUAL_STRING("12345678", sys.wifi.password);
  assert_no_fault();
}

void test_system_wifi_password_63_and_64_chars_valid(void) {
  char wifi[160];
  char pass[65];
  memset(pass, 'a', 63);
  pass[63] = '\0';
  snprintf(wifi, sizeof(wifi), "{\"ssid\":\"plant\",\"password\":\"%s\"}", pass);
  parse_wifi(wifi);
  TEST_ASSERT_EQUAL_STRING(pass, sys.wifi.password);
  assert_no_fault();

  setUp();
  memset(pass, 'f', 64);  // hex PSK
  pass[64] = '\0';
  snprintf(wifi, sizeof(wifi), "{\"ssid\":\"plant\",\"password\":\"%s\"}", pass);
  parse_wifi(wifi);
  TEST_ASSERT_EQUAL_STRING(pass, sys.wifi.password);
  assert_no_fault();
}

// 65: does not fit, "too long" + default as before; no length fault on top.
void test_system_wifi_password_65_chars_too_long_only(void) {
  char wifi[160];
  char pass[66];
  memset(pass, 'a', 65);
  pass[65] = '\0';
  snprintf(wifi, sizeof(wifi), "{\"ssid\":\"plant\",\"password\":\"%s\"}", pass);
  parse_wifi(wifi);
  TEST_ASSERT_EQUAL_STRING("", sys.wifi.password);
  assert_one_fault("system: wifi.password too long, default used");
}

// A missing key gives the default "" (open network), which is valid.
void test_system_wifi_missing_password_keeps_default_without_fault(void) {
  parse_wifi("{\"ssid\":\"plant\"}");
  TEST_ASSERT_EQUAL_STRING("", sys.wifi.password);
  assert_no_fault();
}

// The built-in defaults pass the new Wi-Fi checks on boot and on save (a
// device running on defaults can be saved from the portal unchanged).
void test_system_wifi_defaults_pass_checks(void) {
  config_system_t def;
  config_system_defaults(&def);
  TEST_ASSERT_EQUAL_STRING("", def.wifi.password);
  TEST_ASSERT_TRUE(def.wifi.reconnectTimeoutMs >= 1000);
  TEST_ASSERT_TRUE(def.wifi.ssid[0] != '\0');
}

void test_system_wifi_password_counts_bytes(void) {
  // 4 characters, 8 bytes of UTF-8: the driver counts bytes.
  parse_wifi("{\"ssid\":\"plant\",\"password\":\"\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\"}");
  assert_no_fault();
}

void test_system_wifi_empty_ssid_and_short_password_two_faults(void) {
  parse_wifi("{\"ssid\":\"\",\"password\":\"short\"}");
  TEST_ASSERT_EQUAL_STRING("", sys.wifi.ssid);
  TEST_ASSERT_EQUAL_STRING("short", sys.wifi.password);
  TEST_ASSERT_EQUAL_UINT16(2, st.faultTotal);
  TEST_ASSERT_EQUAL_STRING(kSsidOffFault, st.faults[0]);
  TEST_ASSERT_EQUAL_STRING(kWifiPassFault, st.faults[1]);
}

void test_system_wifi_reconnect_below_1000_defaults(void) {
  parse_wifi("{\"ssid\":\"plant\",\"reconnectTimeoutMs\":999}");
  TEST_ASSERT_EQUAL_UINT32(20000, sys.wifi.reconnectTimeoutMs);
  assert_one_fault("system: wifi.reconnectTimeoutMs out of range, default used");
}

void test_system_wifi_reconnect_1000_accepted(void) {
  parse_wifi("{\"ssid\":\"plant\",\"reconnectTimeoutMs\":1000}");
  TEST_ASSERT_EQUAL_UINT32(1000, sys.wifi.reconnectTimeoutMs);
  assert_no_fault();
}

// Save path: the required-field check rejects "" with its own fault; the
// boot-only station-off fault is not added.
void test_system_for_save_empty_ssid_one_fault(void) {
  TEST_ASSERT_EQUAL(SYS_OK, parse_wifi_for_save("{\"ssid\":\"\",\"password\":\"wifi-pass\"}"));
  assert_one_fault("system: wifi.ssid empty");
}

void test_system_for_save_short_password_rejected(void) {
  parse_wifi_for_save("{\"ssid\":\"plant\",\"password\":\"1234567\"}");
  assert_one_fault(kWifiPassFault);
}

void test_system_for_save_open_network_and_valid_password_accepted(void) {
  parse_wifi_for_save("{\"ssid\":\"plant\",\"password\":\"\"}");
  assert_no_fault();
  setUp();
  parse_wifi_for_save("{\"ssid\":\"plant\",\"password\":\"12345678\"}");
  assert_no_fault();
  TEST_ASSERT_EQUAL_STRING("12345678", sys.wifi.password);
}

void test_system_for_save_reconnect_below_1000_rejected(void) {
  parse_wifi_for_save("{\"ssid\":\"plant\",\"reconnectTimeoutMs\":999}");
  assert_one_fault("system: wifi.reconnectTimeoutMs out of range, default used");
}

void test_system_null_args_rejected(void) {
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, config_parse_system("{}", 2, NULL, &st));
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, config_parse_system("{}", 2, &sys, NULL));
}

// --------------------------------------------------------------- tags: file level

void test_tags_null_gives_zero_tags(void) {
  TEST_ASSERT_EQUAL(SYS_OK, parse_tags(NULL));
  TEST_ASSERT_EQUAL_UINT16(0, list.count);
  TEST_ASSERT_NULL(list.tags);
  TEST_ASSERT_EQUAL(CONFIG_SOURCE_DEFAULTS, st.tagsSource);
  TEST_ASSERT_TRUE(fault_contains("missing or empty"));
}

void test_tags_empty_gives_zero_tags(void) {
  TEST_ASSERT_EQUAL(SYS_OK, parse_tags(""));
  TEST_ASSERT_EQUAL_UINT16(0, list.count);
  TEST_ASSERT_EQUAL(CONFIG_SOURCE_DEFAULTS, st.tagsSource);
  TEST_ASSERT_EQUAL_UINT16(1, st.faultTotal);
}

void test_tags_corrupt_gives_zero_tags(void) {
  TEST_ASSERT_EQUAL(SYS_OK, parse_tags("[{\"tagId\":1,"));
  TEST_ASSERT_EQUAL_UINT16(0, list.count);
  TEST_ASSERT_EQUAL(CONFIG_SOURCE_DEFAULTS, st.tagsSource);
  TEST_ASSERT_EQUAL_UINT16(1, st.faultTotal);
  TEST_ASSERT_EQUAL_STRING("tag_config.json: bad JSON (IncompleteInput), 0 tags", st.faults[0]);
}

void test_tags_root_object_gives_zero_tags(void) {
  TEST_ASSERT_EQUAL(SYS_OK, parse_tags("{\"tags\":[]}"));
  TEST_ASSERT_EQUAL_UINT16(0, list.count);
  TEST_ASSERT_EQUAL(CONFIG_SOURCE_DEFAULTS, st.tagsSource);
  TEST_ASSERT_TRUE(fault_contains("root not an array"));
}

void test_tags_empty_array_is_valid_zero_tags(void) {
  TEST_ASSERT_EQUAL(SYS_OK, parse_tags("[]"));
  TEST_ASSERT_EQUAL_UINT16(0, list.count);
  TEST_ASSERT_NULL(list.tags);
  TEST_ASSERT_EQUAL(CONFIG_SOURCE_FILE, st.tagsSource);
  TEST_ASSERT_EQUAL_UINT16(0, st.faultTotal);
  TEST_ASSERT_FALSE(config_has_faults(&st));
}

// ---------------------------------------------------------------- tags: content

void test_tags_valid_list(void) {
  const char* json =
      "[" TAG_OK(2, "XP/A") ","
      "{\"tagId\":7,\"name\":\"F\",\"unit\":\"bar\",\"topic\":\"XP/B\","
      "\"topicType\":\"SUBSCRIBE\",\"source\":\"MODBUS\",\"access\":\"READ_WRITE\","
      "\"dataType\":\"TAG_FLOAT32\",\"modbus\":{\"slaveId\":247,\"address\":65535,"
      "\"quantity\":2,\"functionCode\":16,\"wordOrder\":\"WORD_DCBA\"}}]";
  TEST_ASSERT_EQUAL(SYS_OK, parse_tags(json));
  TEST_ASSERT_EQUAL_UINT16(2, list.count);
  TEST_ASSERT_EQUAL_UINT16(2, st.tagsLoaded);
  TEST_ASSERT_EQUAL_UINT16(0, st.tagsSkipped);
  TEST_ASSERT_EQUAL_UINT16(0, st.faultTotal);
  TEST_ASSERT_EQUAL(CONFIG_SOURCE_FILE, st.tagsSource);

  const tag_config_t* a = &list.tags[0];
  TEST_ASSERT_EQUAL_UINT32(2, a->tagId);
  TEST_ASSERT_EQUAL_STRING("N2", a->name);
  TEST_ASSERT_EQUAL_STRING("U", a->unit);
  TEST_ASSERT_EQUAL_STRING("XP/A", a->topic);
  TEST_ASSERT_EQUAL(TAG_TOPIC_TYPE_PUBLISH, a->topicType);
  TEST_ASSERT_EQUAL(TAG_SOURCE_MODBUS, a->source);
  TEST_ASSERT_EQUAL(TAG_ACCESS_READ_ONLY, a->access);
  TEST_ASSERT_EQUAL(TAG_UINT16, a->dataType);
  TEST_ASSERT_EQUAL_UINT8(2, a->sourceConfig.modbus.slaveId);
  TEST_ASSERT_EQUAL_UINT16(12, a->sourceConfig.modbus.address);
  TEST_ASSERT_EQUAL_UINT16(1, a->sourceConfig.modbus.quantity);
  TEST_ASSERT_EQUAL_UINT8(3, a->sourceConfig.modbus.functionCode);
  TEST_ASSERT_EQUAL(WORD_CDAB, a->sourceConfig.modbus.wordOrder);

  const tag_config_t* b = &list.tags[1];
  TEST_ASSERT_EQUAL_UINT32(7, b->tagId);
  TEST_ASSERT_EQUAL(TAG_TOPIC_TYPE_SUBSCRIBE, b->topicType);
  TEST_ASSERT_EQUAL(TAG_ACCESS_READ_WRITE, b->access);
  TEST_ASSERT_EQUAL(TAG_FLOAT32, b->dataType);
  TEST_ASSERT_EQUAL_UINT8(247, b->sourceConfig.modbus.slaveId);
  TEST_ASSERT_EQUAL_UINT16(65535, b->sourceConfig.modbus.address);
  TEST_ASSERT_EQUAL_UINT16(2, b->sourceConfig.modbus.quantity);
  TEST_ASSERT_EQUAL_UINT8(16, b->sourceConfig.modbus.functionCode);
  TEST_ASSERT_EQUAL(WORD_DCBA, b->sourceConfig.modbus.wordOrder);
}

void test_tags_example_file_parses(void) {
  size_t n = read_repo_file("tags.json");
  TEST_ASSERT_EQUAL(SYS_OK, config_parse_tags(fileBuf, n, &list, &st));
  TEST_ASSERT_EQUAL_UINT16(2, list.count);
  TEST_ASSERT_EQUAL_UINT16(0, st.faultTotal);
}

void test_tags_shipped_file_parses_without_faults(void) {
  size_t n = read_repo_file("data/tag_config.json");
  TEST_ASSERT_TRUE(n > 0);  // must not be the old 0-byte file
  TEST_ASSERT_EQUAL(SYS_OK, config_parse_tags(fileBuf, n, &list, &st));
  TEST_ASSERT_EQUAL(CONFIG_SOURCE_FILE, st.tagsSource);
  TEST_ASSERT_EQUAL_UINT16(0, st.faultTotal);
  TEST_ASSERT_EQUAL_UINT16(0, st.tagsSkipped);
}

void test_tags_not_enough_memory_to_parse_gives_zero_tags(void) {
  char json[512];
  snprintf(json, sizeof(json), "[%s]", TAG_OK(1, "a"));
  config_set_parse_memory_limit(1);
  TEST_ASSERT_EQUAL(SYS_OK, parse_tags(json));
  TEST_ASSERT_EQUAL_UINT16(0, list.count);
  TEST_ASSERT_NULL(list.tags);
  TEST_ASSERT_EQUAL(CONFIG_SOURCE_DEFAULTS, st.tagsSource);
  TEST_ASSERT_EQUAL_UINT16(1, st.faultTotal);
  TEST_ASSERT_EQUAL_STRING("tag_config.json: not enough memory to parse, 0 tags", st.faults[0]);
  TEST_ASSERT_TRUE(st.noMemory);
}

void test_tags_fallback_frees_list_one_fault(void) {
  char json[512];
  snprintf(json, sizeof(json), "[%s]", TAG_OK(1, "a"));
  TEST_ASSERT_EQUAL(SYS_OK, parse_tags(json));
  TEST_ASSERT_EQUAL_UINT16(1, list.count);
  config_tags_fallback(&list, &st, "not enough memory for registry");
  TEST_ASSERT_NULL(list.tags);
  TEST_ASSERT_EQUAL_UINT16(0, list.count);
  TEST_ASSERT_EQUAL_UINT16(0, st.tagsLoaded);
  TEST_ASSERT_EQUAL(CONFIG_SOURCE_DEFAULTS, st.tagsSource);
  TEST_ASSERT_EQUAL_UINT16(1, st.faultTotal);
  TEST_ASSERT_EQUAL_STRING("tag_config.json: not enough memory for registry, 0 tags",
                           st.faults[0]);
}

void test_tags_omitted_quantity_derived_from_datatype(void) {
  const char* json =
      "["
      "{\"tagId\":1,\"topic\":\"a\",\"dataType\":\"TAG_UINT32\",\"modbus\":{}},"
      "{\"tagId\":2,\"topic\":\"b\",\"dataType\":\"TAG_INT32\",\"modbus\":{}},"
      "{\"tagId\":3,\"topic\":\"c\",\"dataType\":\"TAG_FLOAT32\",\"modbus\":{}},"
      "{\"tagId\":4,\"topic\":\"d\",\"dataType\":\"TAG_BOOL\",\"modbus\":{}},"
      "{\"tagId\":5,\"topic\":\"e\",\"dataType\":\"TAG_UINT16\",\"modbus\":{}},"
      "{\"tagId\":6,\"topic\":\"f\",\"dataType\":\"TAG_STRING\",\"modbus\":{}}"
      "]";
  TEST_ASSERT_EQUAL(SYS_OK, parse_tags(json));
  TEST_ASSERT_EQUAL_UINT16(6, list.count);
  TEST_ASSERT_EQUAL_UINT16(0, st.faultTotal);
  TEST_ASSERT_EQUAL_UINT16(2, list.tags[0].sourceConfig.modbus.quantity);
  TEST_ASSERT_EQUAL_UINT16(2, list.tags[1].sourceConfig.modbus.quantity);
  TEST_ASSERT_EQUAL_UINT16(2, list.tags[2].sourceConfig.modbus.quantity);
  TEST_ASSERT_EQUAL_UINT16(1, list.tags[3].sourceConfig.modbus.quantity);
  TEST_ASSERT_EQUAL_UINT16(1, list.tags[4].sourceConfig.modbus.quantity);
  TEST_ASSERT_EQUAL_UINT16(1, list.tags[5].sourceConfig.modbus.quantity);
}

void test_tags_word_orders_and_can_source(void) {
  const char* json =
      "["
      "{\"tagId\":1,\"topic\":\"a\",\"dataType\":\"TAG_UINT32\","
      "\"modbus\":{\"quantity\":2,\"wordOrder\":\"WORD_ABCD\"}},"
      "{\"tagId\":2,\"topic\":\"b\",\"dataType\":\"TAG_UINT32\","
      "\"modbus\":{\"quantity\":2,\"wordOrder\":\"WORD_BADC\"}},"
      "{\"tagId\":3,\"topic\":\"c\",\"dataType\":\"TAG_UINT32\","
      "\"modbus\":{\"quantity\":2,\"wordOrder\":\"WORD_CDAB\"}},"
      "{\"tagId\":4,\"topic\":\"d\",\"source\":\"CAN\",\"dataType\":\"TAG_UINT16\"}"
      "]";
  TEST_ASSERT_EQUAL(SYS_OK, parse_tags(json));
  TEST_ASSERT_EQUAL_UINT16(4, list.count);
  TEST_ASSERT_EQUAL_UINT16(0, st.faultTotal);
  TEST_ASSERT_EQUAL(WORD_ABCD, list.tags[0].sourceConfig.modbus.wordOrder);
  TEST_ASSERT_EQUAL(WORD_BADC, list.tags[1].sourceConfig.modbus.wordOrder);
  TEST_ASSERT_EQUAL(WORD_CDAB, list.tags[2].sourceConfig.modbus.wordOrder);
  TEST_ASSERT_EQUAL(TAG_SOURCE_CAN, list.tags[3].source);
}

void test_check_file_size(void) {
  TEST_ASSERT_EQUAL(CONFIG_FILE_SIZE_EMPTY, config_check_file_size(0, 100));
  TEST_ASSERT_EQUAL(CONFIG_FILE_SIZE_OK, config_check_file_size(1, 100));
  TEST_ASSERT_EQUAL(CONFIG_FILE_SIZE_OK, config_check_file_size(100, 100));
  TEST_ASSERT_EQUAL(CONFIG_FILE_SIZE_TOO_LARGE, config_check_file_size(101, 100));
}

void test_tags_missing_optional_fields_use_defaults(void) {
  TEST_ASSERT_EQUAL(SYS_OK,
                    parse_tags("[{\"tagId\":1,\"topic\":\"t\",\"dataType\":\"TAG_INT16\","
                               "\"modbus\":{}}]"));
  TEST_ASSERT_EQUAL_UINT16(1, list.count);
  TEST_ASSERT_EQUAL_UINT16(0, st.faultTotal);
  const tag_config_t* t = &list.tags[0];
  TEST_ASSERT_EQUAL_STRING("", t->name);
  TEST_ASSERT_EQUAL_STRING("", t->unit);
  TEST_ASSERT_EQUAL(TAG_TOPIC_TYPE_PUBLISH, t->topicType);
  TEST_ASSERT_EQUAL(TAG_SOURCE_MODBUS, t->source);
  TEST_ASSERT_EQUAL(TAG_ACCESS_READ_ONLY, t->access);
  TEST_ASSERT_EQUAL_UINT8(1, t->sourceConfig.modbus.slaveId);
  TEST_ASSERT_EQUAL_UINT16(0, t->sourceConfig.modbus.address);
  TEST_ASSERT_EQUAL_UINT16(1, t->sourceConfig.modbus.quantity);
  TEST_ASSERT_EQUAL_UINT8(3, t->sourceConfig.modbus.functionCode);
  TEST_ASSERT_EQUAL(WORD_CDAB, t->sourceConfig.modbus.wordOrder);
}

// One bad tag between two good ones: the bad one is skipped with a reason.
static void assert_skipped_with(const char* badTag, const char* reason) {
  char json[1024];
  snprintf(json, sizeof(json), "[%s,%s,%s]", TAG_OK(1, "a"), badTag, TAG_OK(3, "c"));
  TEST_ASSERT_EQUAL(SYS_OK, parse_tags(json));
  TEST_ASSERT_EQUAL_UINT16(2, list.count);
  TEST_ASSERT_EQUAL_UINT32(1, list.tags[0].tagId);
  TEST_ASSERT_EQUAL_UINT32(3, list.tags[1].tagId);
  TEST_ASSERT_EQUAL_UINT16(2, st.tagsLoaded);
  TEST_ASSERT_EQUAL_UINT16(1, st.tagsSkipped);
  TEST_ASSERT_EQUAL(CONFIG_SOURCE_FILE, st.tagsSource);
  TEST_ASSERT_EQUAL_UINT16(1, st.faultTotal);
  TEST_ASSERT_TRUE_MESSAGE(fault_contains(reason), st.faults[0]);
  TEST_ASSERT_TRUE_MESSAGE(fault_contains("skipped"), st.faults[0]);
  TEST_ASSERT_TRUE(config_has_faults(&st));
}

void test_tags_skip_missing_datatype(void) {
  assert_skipped_with("{\"tagId\":9,\"topic\":\"x\",\"modbus\":{\"slaveId\":1}}",
                      "tag 9: missing dataType");
}

void test_tags_skip_unknown_datatype(void) {
  assert_skipped_with(
      "{\"tagId\":9,\"topic\":\"x\",\"dataType\":\"TAG_DOUBLE\",\"modbus\":{\"slaveId\":1}}",
      "tag 9: unknown dataType");
}

void test_tags_skip_datatype_wrong_type(void) {
  assert_skipped_with("{\"tagId\":9,\"topic\":\"x\",\"dataType\":51,\"modbus\":{}}",
                      "unknown dataType");
}

void test_tags_skip_modbus_without_modbus_object(void) {
  assert_skipped_with(
      "{\"tagId\":9,\"topic\":\"x\",\"source\":\"MODBUS\",\"dataType\":\"TAG_BOOL\"}",
      "MODBUS source without modbus object");
}

void test_tags_skip_default_source_without_modbus_object(void) {
  assert_skipped_with("{\"tagId\":9,\"topic\":\"x\",\"dataType\":\"TAG_BOOL\","
                      "\"modbus\":\"slave1\"}",
                      "without modbus object");
}

void test_tags_skip_slave_id_zero(void) {
  assert_skipped_with("{\"tagId\":9,\"topic\":\"x\",\"dataType\":\"TAG_BOOL\","
                      "\"modbus\":{\"slaveId\":0}}",
                      "slaveId not in 1..247");
}

void test_tags_skip_slave_id_248(void) {
  assert_skipped_with("{\"tagId\":9,\"topic\":\"x\",\"dataType\":\"TAG_BOOL\","
                      "\"modbus\":{\"slaveId\":248}}",
                      "slaveId not in 1..247");
}

void test_tags_skip_quantity_mismatch_uint32(void) {
  assert_skipped_with("{\"tagId\":9,\"topic\":\"x\",\"dataType\":\"TAG_UINT32\","
                      "\"modbus\":{\"quantity\":1}}",
                      "quantity does not match dataType");
}

void test_tags_skip_quantity_mismatch_bool(void) {
  assert_skipped_with("{\"tagId\":9,\"topic\":\"x\",\"dataType\":\"TAG_BOOL\","
                      "\"modbus\":{\"quantity\":2}}",
                      "quantity does not match dataType");
}

void test_tags_skip_quantity_zero_string(void) {
  assert_skipped_with("{\"tagId\":9,\"topic\":\"x\",\"dataType\":\"TAG_STRING\","
                      "\"modbus\":{\"quantity\":0}}",
                      "quantity does not match dataType");
}

void test_tags_skip_missing_topic(void) {
  assert_skipped_with("{\"tagId\":9,\"dataType\":\"TAG_BOOL\",\"modbus\":{}}",
                      "missing or empty topic");
}

void test_tags_skip_empty_topic(void) {
  assert_skipped_with("{\"tagId\":9,\"topic\":\"\",\"dataType\":\"TAG_BOOL\",\"modbus\":{}}",
                      "missing or empty topic");
}

void test_tags_skip_duplicate_tag_id_keeps_first(void) {
  assert_skipped_with(TAG_OK(1, "dup"), "tag 1: duplicate tagId");
  TEST_ASSERT_EQUAL_STRING("a", list.tags[0].topic);  // first one kept
}

// ---------------------------------------------- tags: duplicate topic (ISS-003)
// The subscriber finds a command tag by topic (first match), so topics must be
// unique: first tag wins, later duplicates are skipped.

#define TAG_SUB(id, topic)                                                   \
  "{\"tagId\":" #id ",\"name\":\"S" #id "\",\"topic\":\"" topic "\","        \
  "\"topicType\":\"SUBSCRIBE\",\"source\":\"MODBUS\",\"access\":\"READ_WRITE\"," \
  "\"dataType\":\"TAG_UINT16\",\"modbus\":{\"slaveId\":2,\"address\":" #id "," \
  "\"functionCode\":6}}"

static void assert_two_tags_second_skipped(const char* first, const char* second,
                                           const char* exactFault) {
  char json[1024];
  snprintf(json, sizeof(json), "[%s,%s]", first, second);
  TEST_ASSERT_EQUAL(SYS_OK, parse_tags(json));
  TEST_ASSERT_EQUAL_UINT16(1, list.count);
  TEST_ASSERT_EQUAL_UINT32(1, list.tags[0].tagId);  // first one kept
  TEST_ASSERT_EQUAL_UINT16(1, st.tagsLoaded);
  TEST_ASSERT_EQUAL_UINT16(1, st.tagsSkipped);
  TEST_ASSERT_EQUAL_UINT16(1, st.faultTotal);
  TEST_ASSERT_EQUAL_STRING(exactFault, st.faults[0]);
}

void test_tags_skip_duplicate_topic_two_publish(void) {
  assert_skipped_with(TAG_OK(2, "a"), "tag 2: duplicate topic");
  TEST_ASSERT_EQUAL_STRING("tag 2: duplicate topic, skipped", st.faults[0]);
}

void test_tags_skip_duplicate_topic_publish_then_subscribe(void) {
  assert_two_tags_second_skipped(TAG_OK(1, "plant/t1"), TAG_SUB(2, "plant/t1"),
                                 "tag 2: duplicate topic, skipped");
  TEST_ASSERT_EQUAL(TAG_TOPIC_TYPE_PUBLISH, list.tags[0].topicType);
}

void test_tags_skip_duplicate_topic_subscribe_then_publish(void) {
  assert_two_tags_second_skipped(TAG_SUB(1, "plant/cmd"), TAG_OK(2, "plant/cmd"),
                                 "tag 2: duplicate topic, skipped");
  TEST_ASSERT_EQUAL(TAG_TOPIC_TYPE_SUBSCRIBE, list.tags[0].topicType);
}

void test_tags_skip_duplicate_topic_two_subscribe(void) {
  assert_two_tags_second_skipped(TAG_SUB(1, "plant/cmd"), TAG_SUB(2, "plant/cmd"),
                                 "tag 2: duplicate topic, skipped");
  TEST_ASSERT_EQUAL_STRING("plant/cmd", list.tags[0].topic);
}

// MQTT topics are case-sensitive; prefixes and a trailing '/' are other topics.
void test_tags_topics_differing_in_case_or_suffix_are_kept(void) {
  const char* json = "[" TAG_OK(1, "Plant/T") "," TAG_OK(2, "plant/t") "," TAG_OK(3, "plant/t/")
                     "," TAG_OK(4, "plant") "," TAG_SUB(5, "PLANT/T") "]";
  TEST_ASSERT_EQUAL(SYS_OK, parse_tags(json));
  TEST_ASSERT_EQUAL_UINT16(5, list.count);
  TEST_ASSERT_EQUAL_UINT16(0, st.faultTotal);
}

// Both repeated: reported as duplicate tagId (checked first), one fault.
void test_tags_duplicate_tag_id_and_topic_reports_tag_id(void) {
  assert_two_tags_second_skipped(TAG_OK(1, "a"), TAG_SUB(1, "a"),
                                 "tag 1: duplicate tagId, skipped");
}

// Only kept tags reserve a topic: a skipped tag does not block a later one.
void test_tags_skipped_tag_does_not_reserve_topic(void) {
  const char* json =
      "[{\"tagId\":1,\"topic\":\"x\",\"modbus\":{}}," TAG_OK(2, "x") "]";
  TEST_ASSERT_EQUAL(SYS_OK, parse_tags(json));
  TEST_ASSERT_EQUAL_UINT16(1, list.count);
  TEST_ASSERT_EQUAL_UINT32(2, list.tags[0].tagId);
  TEST_ASSERT_EQUAL_STRING("tag 1: missing dataType, skipped", st.faults[0]);
  TEST_ASSERT_EQUAL_UINT16(1, st.faultTotal);
}

// "t/122789" and "t/339192" have the same 32-bit FNV-1a hash (the pre-filter
// of the check): different topics must still both be kept.
void test_tags_topic_hash_collision_is_not_a_duplicate(void) {
  const char* json = "[" TAG_OK(1, "t/122789") "," TAG_OK(2, "t/339192") "]";
  TEST_ASSERT_EQUAL(SYS_OK, parse_tags(json));
  TEST_ASSERT_EQUAL_UINT16(2, list.count);
  TEST_ASSERT_EQUAL_UINT16(0, st.faultTotal);
}

// Many tags: every distinct topic kept, every repeat (anywhere) skipped.
void test_tags_duplicate_topics_among_many_tags(void) {
  enum { N = 600 };
  static char json[N * 240 + 64];
  size_t pos = 0;
  json[pos++] = '[';
  for (int i = 0; i < N; i++) {
    // Tags 400..599 repeat the topics of tags 0..199.
    int topicNo = i < 400 ? i : i - 400;
    pos += (size_t)snprintf(json + pos, sizeof(json) - pos,
                            "%s{\"tagId\":%d,\"topic\":\"site/gw/tag/%d\",\"source\":\"CAN\","
                            "\"dataType\":\"TAG_UINT16\"}",
                            i == 0 ? "" : ",", i, topicNo);
  }
  json[pos++] = ']';
  json[pos] = '\0';
  TEST_ASSERT_EQUAL(SYS_OK, config_parse_tags(json, pos, &list, &st));
  TEST_ASSERT_EQUAL_UINT16(400, list.count);
  TEST_ASSERT_EQUAL_UINT16(200, st.tagsSkipped);
  TEST_ASSERT_EQUAL_UINT16(200, st.faultTotal);
  TEST_ASSERT_EQUAL_UINT32(399, list.tags[399].tagId);
  TEST_ASSERT_EQUAL_STRING("tag 400: duplicate topic, skipped", st.faults[0]);
}

// ------------------------------- tags: topic length and wildcards (ISS-003)
// The MQTT client drops received topics over TAG_TOPIC_MAX_LEN (127) bytes;
// '+' and '#' are filter wildcards, never part of a tag topic.

// Parses [TAG_OK(1,"a"), <tag 2 with `topic` and topicType>, TAG_OK(3,"c")].
static sys_status_t parse_with_topic(const char* topic, const char* topicType) {
  static char json[2048];
  snprintf(json, sizeof(json),
           "[" TAG_OK(1, "a") ",{\"tagId\":2,\"topic\":\"%s\",\"topicType\":\"%s\","
           "\"access\":\"READ_WRITE\",\"dataType\":\"TAG_UINT16\","
           "\"modbus\":{\"functionCode\":6}}," TAG_OK(3, "c") "]",
           topic, topicType);
  // Several parses per test: start each from the setUp() state.
  config_tag_list_free(&list);
  config_status_reset(&st);
  return parse_tags(json);
}

static void assert_topic_kept(const char* topic, const char* topicType) {
  TEST_ASSERT_EQUAL(SYS_OK, parse_with_topic(topic, topicType));
  TEST_ASSERT_EQUAL_UINT16_MESSAGE(3, list.count, topic);
  TEST_ASSERT_EQUAL_UINT16_MESSAGE(0, st.faultTotal, st.faults[0]);
  TEST_ASSERT_EQUAL_STRING(topic, list.tags[1].topic);
}

static void assert_topic_skipped(const char* topic, const char* topicType,
                                 const char* exactFault) {
  TEST_ASSERT_EQUAL(SYS_OK, parse_with_topic(topic, topicType));
  TEST_ASSERT_EQUAL_UINT16_MESSAGE(2, list.count, topic);
  TEST_ASSERT_EQUAL_UINT32(1, list.tags[0].tagId);
  TEST_ASSERT_EQUAL_UINT32(3, list.tags[1].tagId);
  TEST_ASSERT_EQUAL_UINT16(1, st.tagsSkipped);
  TEST_ASSERT_EQUAL_UINT16(1, st.faultTotal);
  TEST_ASSERT_EQUAL_STRING_MESSAGE(exactFault, st.faults[0], topic);
}

// "plant/" followed by 'x' up to `len` bytes in total.
static const char* topic_of_len(size_t len) {
  static char buf[256];
  memset(buf, 'x', sizeof(buf));
  memcpy(buf, "plant/", 6);
  buf[len] = '\0';
  return buf;
}

static const char* const kTooLong = "tag 2: topic longer than 127 chars, skipped";
static const char* const kWildcard = "tag 2: topic contains MQTT wildcard (+ or #), skipped";

void test_tags_topic_127_bytes_kept(void) {
  TEST_ASSERT_EQUAL(127, TAG_TOPIC_MAX_LEN);
  assert_topic_kept(topic_of_len(127), "PUBLISH");
  TEST_ASSERT_EQUAL_size_t(127, strlen(list.tags[1].topic));
  assert_topic_kept(topic_of_len(127), "SUBSCRIBE");
}

void test_tags_skip_topic_128_bytes(void) {
  assert_topic_skipped(topic_of_len(128), "PUBLISH", kTooLong);
  assert_topic_skipped(topic_of_len(128), "SUBSCRIBE", kTooLong);
  assert_topic_skipped(topic_of_len(200), "SUBSCRIBE", kTooLong);
}

// Counted in bytes as the MQTT client does: 64 x "\xC3\xA9" (e acute) is 64
// characters but 128 bytes.
void test_tags_topic_length_counted_in_bytes(void) {
  char topic[160] = "";
  for (int i = 0; i < 64; i++) strcat(topic, "\xC3\xA9");
  assert_topic_skipped(topic, "PUBLISH", kTooLong);
  topic[126] = '\0';  // 63 x e acute = 126 bytes
  assert_topic_kept(topic, "PUBLISH");
}

void test_tags_skip_topic_with_wildcard_anywhere(void) {
  const char* bad[] = {"+",       "#",         "+/plant", "#/plant", "plant/+/t1",
                       "plant/#", "plant/+",   "plant/t1#", "pl+ant", "site/+/#"};
  for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
    assert_topic_skipped(bad[i], "PUBLISH", kWildcard);
    assert_topic_skipped(bad[i], "SUBSCRIBE", kWildcard);
  }
}

void test_tags_normal_topics_kept(void) {
  const char* good[] = {"plant/line1/t1", "/plant", "plant/", "a//b", "p",
                        "site gw/temp 1", "$aws/things/gw/shadow/update"};
  for (size_t i = 0; i < sizeof(good) / sizeof(good[0]); i++) {
    assert_topic_kept(good[i], "PUBLISH");
    assert_topic_kept(good[i], "SUBSCRIBE");
  }
}

// Too long and a wildcard: one fault, the length one (checked first).
void test_tags_topic_too_long_with_wildcard_reports_length(void) {
  char topic[200];
  strcpy(topic, topic_of_len(150));
  topic[10] = '+';
  assert_topic_skipped(topic, "PUBLISH", kTooLong);
}

// An invalid topic is rejected before the uniqueness check: it reserves no
// topic, so a repeat reports the same reason, never "duplicate topic".
void test_tags_invalid_topic_does_not_reserve_topic(void) {
  const char* json = "[" TAG_OK(1, "plant/#") "," TAG_OK(2, "plant/#") "," TAG_OK(3, "c") "]";
  TEST_ASSERT_EQUAL(SYS_OK, parse_tags(json));
  TEST_ASSERT_EQUAL_UINT16(1, list.count);
  TEST_ASSERT_EQUAL_UINT32(3, list.tags[0].tagId);
  TEST_ASSERT_EQUAL_UINT16(2, st.faultTotal);
  TEST_ASSERT_EQUAL_STRING("tag 1: topic contains MQTT wildcard (+ or #), skipped",
                           st.faults[0]);
  TEST_ASSERT_EQUAL_STRING(kWildcard, st.faults[1]);
}

// The longest label fits the fault buffer (CONFIG_FAULT_MSG_LEN) uncut.
void test_tags_wildcard_fault_text_fits_with_max_tag_id(void) {
  const char* json = "[" TAG_OK(2147483647, "a/+") "]";
  TEST_ASSERT_EQUAL(SYS_OK, parse_tags(json));
  TEST_ASSERT_EQUAL_UINT16(0, list.count);
  TEST_ASSERT_EQUAL_STRING("tag 2147483647: topic contains MQTT wildcard (+ or #), skipped",
                           st.faults[0]);
}

void test_tags_skip_non_object_entry_by_index(void) {
  assert_skipped_with("42", "tag[1]: not an object");
}

void test_tags_skip_missing_tag_id(void) {
  assert_skipped_with("{\"topic\":\"x\",\"dataType\":\"TAG_BOOL\",\"modbus\":{}}",
                      "tag[1]: missing tagId");
}

void test_tags_skip_tag_id_string(void) {
  assert_skipped_with("{\"tagId\":\"5\",\"topic\":\"x\",\"dataType\":\"TAG_BOOL\",\"modbus\":{}}",
                      "tag[1]: invalid tagId");
}

void test_tags_skip_tag_id_negative(void) {
  assert_skipped_with("{\"tagId\":-1,\"topic\":\"x\",\"dataType\":\"TAG_BOOL\",\"modbus\":{}}",
                      "tag[1]: invalid tagId");
}

void test_tags_skip_tag_id_fractional(void) {
  assert_skipped_with("{\"tagId\":2.5,\"topic\":\"x\",\"dataType\":\"TAG_BOOL\",\"modbus\":{}}",
                      "tag[1]: invalid tagId");
}

void test_tags_skip_tag_id_above_uint32(void) {
  assert_skipped_with(
      "{\"tagId\":4294967296,\"topic\":\"x\",\"dataType\":\"TAG_BOOL\",\"modbus\":{}}",
      "tag[1]: invalid tagId");
}

void test_tags_skip_tag_id_bool(void) {
  assert_skipped_with("{\"tagId\":true,\"topic\":\"x\",\"dataType\":\"TAG_BOOL\",\"modbus\":{}}",
                      "tag[1]: invalid tagId");
}

// TAG_ID_MAX: the top token bit is reserved for Modbus writes (ISS-009).
void test_tags_tag_id_max_accepted(void) {
  TEST_ASSERT_EQUAL_UINT32(2147483647UL, TAG_ID_MAX);
  TEST_ASSERT_EQUAL(SYS_OK, parse_tags("[{\"tagId\":2147483647,\"topic\":\"x\","
                                       "\"dataType\":\"TAG_BOOL\",\"modbus\":{}}]"));
  TEST_ASSERT_EQUAL_UINT16(1, list.count);
  TEST_ASSERT_EQUAL_UINT16(0, st.faultTotal);
  TEST_ASSERT_EQUAL_UINT32(2147483647UL, list.tags[0].tagId);
}

void test_tags_skip_tag_id_max_plus_one(void) {
  assert_skipped_with(
      "{\"tagId\":2147483648,\"topic\":\"x\",\"dataType\":\"TAG_BOOL\",\"modbus\":{}}",
      "tag[1]: tagId above 2147483647, skipped");
}

void test_tags_skip_tag_id_max_uint32(void) {
  assert_skipped_with(
      "{\"tagId\":4294967295,\"topic\":\"x\",\"dataType\":\"TAG_BOOL\",\"modbus\":{}}",
      "tag[1]: tagId above 2147483647, skipped");
}

void test_tags_tag_id_too_large_fault_exact_text(void) {
  TEST_ASSERT_EQUAL(SYS_OK, parse_tags("[{\"tagId\":2147483648,\"topic\":\"x\","
                                       "\"dataType\":\"TAG_BOOL\",\"modbus\":{}}]"));
  TEST_ASSERT_EQUAL_UINT16(0, list.count);
  TEST_ASSERT_EQUAL_UINT16(1, st.faultTotal);
  TEST_ASSERT_EQUAL_STRING("tag[0]: tagId above 2147483647, skipped", st.faults[0]);
}

// Unchanged: 0 is a valid tagId.
void test_tags_tag_id_zero_accepted(void) {
  TEST_ASSERT_EQUAL(SYS_OK, parse_tags("[{\"tagId\":0,\"topic\":\"x\","
                                       "\"dataType\":\"TAG_BOOL\",\"modbus\":{}}]"));
  TEST_ASSERT_EQUAL_UINT16(1, list.count);
  TEST_ASSERT_EQUAL_UINT16(0, st.faultTotal);
  TEST_ASSERT_EQUAL_UINT32(0, list.tags[0].tagId);
}

void test_tags_skip_explicit_quantity_mismatch_still_skipped(void) {
  assert_skipped_with("{\"tagId\":9,\"topic\":\"x\",\"dataType\":\"TAG_FLOAT32\","
                      "\"modbus\":{\"quantity\":1}}",
                      "tag 9: quantity does not match dataType");
}

void test_tags_skip_address_out_of_range(void) {
  assert_skipped_with("{\"tagId\":9,\"topic\":\"x\",\"dataType\":\"TAG_BOOL\","
                      "\"modbus\":{\"address\":65536}}",
                      "invalid address");
}

void test_tags_quantity_rules_per_type(void) {
  const char* json =
      "["
      "{\"tagId\":1,\"topic\":\"a\",\"dataType\":\"TAG_BOOL\",\"modbus\":{\"quantity\":1}},"
      "{\"tagId\":2,\"topic\":\"b\",\"dataType\":\"TAG_UINT16\",\"modbus\":{\"quantity\":1}},"
      "{\"tagId\":3,\"topic\":\"c\",\"dataType\":\"TAG_INT16\",\"modbus\":{\"quantity\":1}},"
      "{\"tagId\":4,\"topic\":\"d\",\"dataType\":\"TAG_UINT32\",\"modbus\":{\"quantity\":2}},"
      "{\"tagId\":5,\"topic\":\"e\",\"dataType\":\"TAG_INT32\",\"modbus\":{\"quantity\":2}},"
      "{\"tagId\":6,\"topic\":\"f\",\"dataType\":\"TAG_FLOAT32\",\"modbus\":{\"quantity\":2}},"
      "{\"tagId\":7,\"topic\":\"g\",\"dataType\":\"TAG_STRING\",\"modbus\":{\"quantity\":10}},"
      "{\"tagId\":8,\"topic\":\"h\",\"dataType\":\"TAG_INT16\",\"modbus\":{\"quantity\":2}},"
      "{\"tagId\":9,\"topic\":\"i\",\"dataType\":\"TAG_FLOAT32\",\"modbus\":{\"quantity\":4}}"
      "]";
  TEST_ASSERT_EQUAL(SYS_OK, parse_tags(json));
  TEST_ASSERT_EQUAL_UINT16(7, list.count);
  TEST_ASSERT_EQUAL_UINT16(2, st.tagsSkipped);
  TEST_ASSERT_TRUE(fault_contains("tag 8: quantity"));
  TEST_ASSERT_TRUE(fault_contains("tag 9: quantity"));
}

void test_tags_non_modbus_source_needs_no_modbus_object(void) {
  TEST_ASSERT_EQUAL(SYS_OK, parse_tags("[{\"tagId\":1,\"topic\":\"t\",\"source\":\"SYSTEM\","
                                       "\"dataType\":\"TAG_UINT32\"}]"));
  TEST_ASSERT_EQUAL_UINT16(1, list.count);
  TEST_ASSERT_EQUAL(TAG_SOURCE_SYSTEM, list.tags[0].source);
  TEST_ASSERT_EQUAL_UINT16(0, st.faultTotal);
}

void test_tags_unknown_enums_keep_default_with_fault(void) {
  TEST_ASSERT_EQUAL(SYS_OK,
                    parse_tags("[{\"tagId\":5,\"topic\":\"t\",\"dataType\":\"TAG_BOOL\","
                               "\"topicType\":\"BOTH\",\"access\":\"RW\",\"source\":\"MODBUSX\","
                               "\"modbus\":{\"wordOrder\":\"WORD_XYZ\"}}]"));
  TEST_ASSERT_EQUAL_UINT16(1, list.count);
  TEST_ASSERT_EQUAL_UINT16(0, st.tagsSkipped);
  const tag_config_t* t = &list.tags[0];
  TEST_ASSERT_EQUAL(TAG_TOPIC_TYPE_PUBLISH, t->topicType);
  TEST_ASSERT_EQUAL(TAG_ACCESS_READ_ONLY, t->access);
  TEST_ASSERT_EQUAL(TAG_SOURCE_MODBUS, t->source);
  TEST_ASSERT_EQUAL(WORD_CDAB, t->sourceConfig.modbus.wordOrder);
  TEST_ASSERT_EQUAL_UINT16(4, st.faultTotal);
  TEST_ASSERT_TRUE(fault_contains("tag 5: unknown topicType"));
  TEST_ASSERT_TRUE(fault_contains("tag 5: unknown access"));
  TEST_ASSERT_TRUE(fault_contains("tag 5: unknown source"));
  TEST_ASSERT_TRUE(fault_contains("tag 5: unknown wordOrder"));
}

/* ------------------------------------------- acceptRetained (ADR 0019) */

#define CMD_TAG(id, extra)                                                     \
  "{\"tagId\":" #id ",\"topic\":\"cmd/" #id "\",\"topicType\":\"SUBSCRIBE\","  \
  "\"access\":\"READ_WRITE\",\"dataType\":\"TAG_UINT16\",\"modbus\":{}" extra "}"

void test_tags_accept_retained_absent_is_false(void) {
  TEST_ASSERT_EQUAL(SYS_OK, parse_tags("[" CMD_TAG(1, "") "]"));
  TEST_ASSERT_EQUAL_UINT16(1, list.count);
  TEST_ASSERT_EQUAL_UINT16(0, st.faultTotal);
  TEST_ASSERT_FALSE(list.tags[0].acceptRetained);
}

void test_tags_accept_retained_null_is_false(void) {
  TEST_ASSERT_EQUAL(SYS_OK, parse_tags("[" CMD_TAG(1, ",\"acceptRetained\":null") "]"));
  TEST_ASSERT_EQUAL_UINT16(1, list.count);
  TEST_ASSERT_EQUAL_UINT16(0, st.faultTotal);
  TEST_ASSERT_FALSE(list.tags[0].acceptRetained);
}

void test_tags_accept_retained_true_and_false_parsed(void) {
  TEST_ASSERT_EQUAL(SYS_OK, parse_tags("[" CMD_TAG(1, ",\"acceptRetained\":true") ","
                                       CMD_TAG(2, ",\"acceptRetained\":false") "]"));
  TEST_ASSERT_EQUAL_UINT16(2, list.count);
  TEST_ASSERT_EQUAL_UINT16(0, st.faultTotal);
  TEST_ASSERT_TRUE(list.tags[0].acceptRetained);
  TEST_ASSERT_FALSE(list.tags[1].acceptRetained);
}

// No effect on a tag that cannot receive commands: kept, no fault.
void test_tags_accept_retained_on_publish_tag_kept_without_fault(void) {
  TEST_ASSERT_EQUAL(SYS_OK,
                    parse_tags("[{\"tagId\":1,\"topic\":\"t\",\"topicType\":\"PUBLISH\","
                               "\"access\":\"READ_ONLY\",\"dataType\":\"TAG_UINT16\","
                               "\"modbus\":{},\"acceptRetained\":true}]"));
  TEST_ASSERT_EQUAL_UINT16(1, list.count);
  TEST_ASSERT_EQUAL_UINT16(0, st.faultTotal);
  TEST_ASSERT_TRUE(list.tags[0].acceptRetained);
}

void test_tags_skip_accept_retained_string(void) {
  assert_skipped_with(CMD_TAG(9, ",\"acceptRetained\":\"true\""),
                      "tag 9: acceptRetained not a boolean, skipped");
}

void test_tags_skip_accept_retained_number(void) {
  assert_skipped_with(CMD_TAG(9, ",\"acceptRetained\":1"),
                      "tag 9: acceptRetained not a boolean, skipped");
}

void test_tags_skip_accept_retained_zero(void) {
  assert_skipped_with(CMD_TAG(9, ",\"acceptRetained\":0"), "acceptRetained not a boolean");
}

void test_tags_skip_accept_retained_object(void) {
  assert_skipped_with(CMD_TAG(9, ",\"acceptRetained\":{}"), "acceptRetained not a boolean");
}

void test_tags_skip_accept_retained_array(void) {
  assert_skipped_with(CMD_TAG(9, ",\"acceptRetained\":[true]"), "acceptRetained not a boolean");
}

// Exact text, the whole fault (pins the outcome suffix strip_outcome removes).
void test_tags_accept_retained_fault_exact_text(void) {
  TEST_ASSERT_EQUAL(SYS_OK, parse_tags("[" CMD_TAG(7, ",\"acceptRetained\":\"yes\"") "]"));
  TEST_ASSERT_EQUAL_UINT16(0, list.count);
  TEST_ASSERT_EQUAL_UINT16(1, st.faultTotal);
  TEST_ASSERT_EQUAL_STRING("tag 7: acceptRetained not a boolean, skipped", st.faults[0]);
}

void test_tags_all_invalid_gives_zero_tags(void) {
  TEST_ASSERT_EQUAL(SYS_OK, parse_tags("[{\"tagId\":1},{\"tagId\":2}]"));
  TEST_ASSERT_EQUAL_UINT16(0, list.count);
  TEST_ASSERT_NULL(list.tags);
  TEST_ASSERT_EQUAL_UINT16(0, st.tagsLoaded);
  TEST_ASSERT_EQUAL_UINT16(2, st.tagsSkipped);
  TEST_ASSERT_EQUAL(CONFIG_SOURCE_FILE, st.tagsSource);
}

void test_tags_strings_are_owned_copies(void) {
  char json[512];
  snprintf(json, sizeof(json), "[%s]", TAG_OK(1, "XP/own"));
  TEST_ASSERT_EQUAL(SYS_OK, parse_tags(json));
  memset(json, 'Z', sizeof(json) - 1);  // input buffer no longer needed
  TEST_ASSERT_EQUAL_STRING("XP/own", list.tags[0].topic);
  TEST_ASSERT_EQUAL_STRING("N1", list.tags[0].name);
  // Handing a string over: set it to NULL, then free the rest.
  char* moved = (char*)list.tags[0].topic;
  list.tags[0].topic = NULL;
  config_tag_list_free(&list);
  TEST_ASSERT_NULL(list.tags);
  TEST_ASSERT_EQUAL_UINT16(0, list.count);
  TEST_ASSERT_EQUAL_STRING("XP/own", moved);
  free(moved);
}

void test_tags_null_args_rejected(void) {
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, config_parse_tags("[]", 2, NULL, &st));
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, config_parse_tags("[]", 2, &list, NULL));
}

// ------------------------------------------------------------------ fault list

void test_faults_cap_at_max_while_total_counts(void) {
  config_set_fault_hook(count_hook);
  char json[2048] = "[";
  for (int i = 0; i < 12; i++) {
    char one[64];
    snprintf(one, sizeof(one), "%s{\"tagId\":%d,\"topic\":\"t\"}", i ? "," : "", i + 100);
    strcat(json, one);
  }
  strcat(json, "]");
  TEST_ASSERT_EQUAL(SYS_OK, parse_tags(json));
  TEST_ASSERT_EQUAL_UINT16(0, list.count);
  TEST_ASSERT_EQUAL_UINT16(12, st.tagsSkipped);
  TEST_ASSERT_EQUAL_UINT8(CONFIG_MAX_FAULTS, st.faultCount);
  TEST_ASSERT_EQUAL_UINT16(12, st.faultTotal);
  TEST_ASSERT_EQUAL(CONFIG_MAX_FAULTS, hookCalls);  // logging is bounded to stored faults
  TEST_ASSERT_TRUE(fault_contains("tag 100:"));
  TEST_ASSERT_TRUE(fault_contains("tag 107:"));
  TEST_ASSERT_FALSE(fault_contains("tag 108:"));
}

void test_faults_are_nul_terminated_and_fit(void) {
  char longText[300];
  memset(longText, 'x', sizeof(longText) - 1);
  longText[sizeof(longText) - 1] = '\0';
  config_status_add_fault(&st, "%s", longText);
  config_status_add_fault(&st, "short");
  TEST_ASSERT_EQUAL_UINT8(2, st.faultCount);
  TEST_ASSERT_EQUAL(CONFIG_FAULT_MSG_LEN - 1, strlen(st.faults[0]));
  TEST_ASSERT_EQUAL('\0', st.faults[0][CONFIG_FAULT_MSG_LEN - 1]);
  TEST_ASSERT_EQUAL_STRING("short", st.faults[1]);
}

void test_faults_from_parsers_fit(void) {
  // Longest messages the parsers produce: big tagId, long field paths.
  parse_sys("{\"publisher\":{\"publishIntervalMs\":0},"
            "\"acquisition\":{\"scanIntervalMs\":\"x\"}}");
  parse_tags("[{\"tagId\":4294967295,\"topic\":\"t\",\"dataType\":\"TAG_BOOL\"},"
             "{\"tagId\":4294967294,\"topic\":\"t\",\"dataType\":\"TAG_UINT32\","
             "\"modbus\":{\"quantity\":3}}]");
  TEST_ASSERT_EQUAL_UINT8(4, st.faultCount);
  for (uint8_t i = 0; i < st.faultCount; i++) {
    TEST_ASSERT_NOT_NULL(memchr(st.faults[i], '\0', CONFIG_FAULT_MSG_LEN));
    // Ends with the full reason, i.e. not truncated.
    TEST_ASSERT_TRUE_MESSAGE(strstr(st.faults[i], "used") || strstr(st.faults[i], "skipped"),
                             st.faults[i]);
  }
}

void test_file_fault_kept_when_list_full(void) {
  config_set_fault_hook(count_hook);
  // 9 wrong-type system fields: 8 stored, 1 only counted.
  TEST_ASSERT_EQUAL(SYS_OK,
                    parse_sys("{\"wifi\":{\"ssid\":1,\"password\":1,\"autoReconnect\":1,"
                              "\"reconnectTimeoutMs\":\"x\"},"
                              "\"mqtt\":{\"broker\":1,\"port\":\"x\",\"username\":1,"
                              "\"password\":1,\"clientId\":1}}"));
  TEST_ASSERT_EQUAL_UINT8(CONFIG_MAX_FAULTS, st.faultCount);
  TEST_ASSERT_EQUAL_UINT16(9, st.faultTotal);
  TEST_ASSERT_EQUAL(CONFIG_MAX_FAULTS, hookCalls);

  TEST_ASSERT_EQUAL(SYS_OK, parse_tags("[{\"tagId\":1,"));
  const char* expected = "tag_config.json: bad JSON (IncompleteInput), 0 tags";
  TEST_ASSERT_EQUAL_UINT8(CONFIG_MAX_FAULTS, st.faultCount);
  TEST_ASSERT_EQUAL_UINT16(10, st.faultTotal);
  TEST_ASSERT_EQUAL_STRING(expected, st.faults[CONFIG_MAX_FAULTS - 1]);
  TEST_ASSERT_EQUAL(CONFIG_MAX_FAULTS + 1, hookCalls);
  TEST_ASSERT_EQUAL_STRING(expected, lastHookMsg);
  // The older field faults keep their order; the newest one made room.
  TEST_ASSERT_EQUAL_STRING("system: wifi.ssid wrong type, default used", st.faults[0]);
  TEST_ASSERT_EQUAL_STRING("system: mqtt.port wrong type, default used", st.faults[5]);
  TEST_ASSERT_EQUAL_STRING("system: mqtt.username wrong type, default used", st.faults[6]);
}

void test_file_faults_never_displace_each_other(void) {
  for (int i = 0; i < 10; i++) config_status_add_fault(&st, "tag %d: x, skipped", i);
  config_status_add_file_fault(&st, "LittleFS mount failed");
  config_system_fallback(&sys, &st, "no filesystem");
  config_tags_fallback(&list, &st, "no filesystem");
  TEST_ASSERT_EQUAL_UINT8(CONFIG_MAX_FAULTS, st.faultCount);
  TEST_ASSERT_EQUAL_UINT16(13, st.faultTotal);
  TEST_ASSERT_EQUAL_STRING("tag 0: x, skipped", st.faults[0]);
  TEST_ASSERT_EQUAL_STRING("tag 4: x, skipped", st.faults[4]);
  TEST_ASSERT_EQUAL_STRING("LittleFS mount failed", st.faults[5]);
  TEST_ASSERT_EQUAL_STRING("system_config.json: no filesystem, defaults used", st.faults[6]);
  TEST_ASSERT_EQUAL_STRING("tag_config.json: no filesystem, 0 tags", st.faults[7]);
}

void test_file_fault_appends_when_room(void) {
  config_set_fault_hook(count_hook);
  config_status_add_fault(&st, "tag 1: x, skipped");
  config_status_add_file_fault(&st, "LittleFS mount failed");
  TEST_ASSERT_EQUAL_UINT8(2, st.faultCount);
  TEST_ASSERT_EQUAL_UINT16(2, st.faultTotal);
  TEST_ASSERT_EQUAL_STRING("LittleFS mount failed", st.faults[1]);
  TEST_ASSERT_EQUAL(2, hookCalls);
}

void test_fault_is_file_level(void) {
  TEST_ASSERT_TRUE(config_fault_is_file_level("system_config.json: x"));
  TEST_ASSERT_TRUE(config_fault_is_file_level("tag_config.json: x"));
  TEST_ASSERT_TRUE(config_fault_is_file_level("LittleFS mount failed"));
  TEST_ASSERT_FALSE(config_fault_is_file_level("system: mqtt.port out of range"));
  TEST_ASSERT_FALSE(config_fault_is_file_level("tag 3: missing topic, skipped"));
  TEST_ASSERT_FALSE(config_fault_is_file_level(NULL));
}

// ------------------------------------------------------- memory limit sweeps

#define SWEEP_MAX_LIMIT 8192
#define SWEEP_REPEATS 1000

static const char* SWEEP_TAGS = "[" TAG_OK(1, "a") "," TAG_OK(2, "b") "]";

// 1 = full parse, 0 = clean out-of-memory fallback; fails on anything else.
static int classify_tags_parse(size_t limit) {
  char msg[48];
  snprintf(msg, sizeof(msg), "limit %lu", (unsigned long)limit);
  config_tag_list_free(&list);
  config_status_reset(&st);
  config_set_parse_memory_limit(limit);
  TEST_ASSERT_EQUAL_MESSAGE(SYS_OK, parse_tags(SWEEP_TAGS), msg);
  if (st.faultTotal == 0) {
    TEST_ASSERT_EQUAL_MESSAGE(CONFIG_SOURCE_FILE, st.tagsSource, msg);
    TEST_ASSERT_EQUAL_UINT16_MESSAGE(2, list.count, msg);
    TEST_ASSERT_EQUAL_UINT16_MESSAGE(2, st.tagsLoaded, msg);
    TEST_ASSERT_EQUAL_STRING_MESSAGE("b", list.tags[1].topic, msg);
    TEST_ASSERT_EQUAL_STRING_MESSAGE("N2", list.tags[1].name, msg);
    TEST_ASSERT_EQUAL_UINT16_MESSAGE(12, list.tags[1].sourceConfig.modbus.address, msg);
    return 1;
  }
  TEST_ASSERT_EQUAL_UINT16_MESSAGE(1, st.faultTotal, msg);
  TEST_ASSERT_EQUAL_STRING_MESSAGE("tag_config.json: not enough memory to parse, 0 tags",
                                   st.faults[0], msg);
  TEST_ASSERT_EQUAL_MESSAGE(CONFIG_SOURCE_DEFAULTS, st.tagsSource, msg);
  TEST_ASSERT_EQUAL_UINT16_MESSAGE(0, list.count, msg);
  TEST_ASSERT_NULL_MESSAGE(list.tags, msg);
  TEST_ASSERT_EQUAL_UINT16_MESSAGE(0, st.tagsLoaded, msg);
  return 0;
}

static int classify_system_parse(size_t limit) {
  char msg[48];
  snprintf(msg, sizeof(msg), "limit %lu", (unsigned long)limit);
  config_status_reset(&st);
  memset(&sys, 0, sizeof(sys));
  config_set_parse_memory_limit(limit);
  TEST_ASSERT_EQUAL_MESSAGE(SYS_OK, parse_sys(FULL_SYSTEM), msg);
  if (st.faultTotal == 0) {
    TEST_ASSERT_EQUAL_MESSAGE(CONFIG_SOURCE_FILE, st.systemSource, msg);
    TEST_ASSERT_EQUAL_STRING_MESSAGE("10.0.0.2", sys.mqtt.broker, msg);
    TEST_ASSERT_EQUAL_UINT16_MESSAGE(8883, sys.mqtt.port, msg);
    TEST_ASSERT_EQUAL_STRING_MESSAGE("secret", sys.portalPassword, msg);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(3000, sys.publishIntervalMs, msg);
    return 1;
  }
  TEST_ASSERT_EQUAL_UINT16_MESSAGE(1, st.faultTotal, msg);
  TEST_ASSERT_EQUAL_STRING_MESSAGE(
      "system_config.json: not enough memory to parse, defaults used", st.faults[0], msg);
  TEST_ASSERT_EQUAL_MESSAGE(CONFIG_SOURCE_DEFAULTS, st.systemSource, msg);
  assert_system_defaults();
  return 0;
}

static void sweep(int (*classify)(size_t)) {
  size_t lowest = 0;
  for (size_t limit = 1; limit <= SWEEP_MAX_LIMIT; limit++) {
    int full = classify(limit);
    if (lowest == 0 && full) lowest = limit;
    if (lowest != 0 && !full) {
      char msg[64];
      snprintf(msg, sizeof(msg), "limit %lu failed after %lu worked", (unsigned long)limit,
               (unsigned long)lowest);
      TEST_FAIL_MESSAGE(msg);
    }
  }
  TEST_ASSERT_TRUE_MESSAGE(lowest > 1, "a 1-byte limit must fail");
  TEST_ASSERT_TRUE_MESSAGE(lowest != 0, "SWEEP_MAX_LIMIT too small to parse fully");
  // No drift in the running total: the tightest working limit keeps working.
  for (int i = 0; i < SWEEP_REPEATS; i++) {
    TEST_ASSERT_EQUAL(1, classify(lowest));
  }
  TEST_ASSERT_EQUAL(0, classify(lowest - 1));
}

void test_tags_memory_limit_sweep(void) { sweep(classify_tags_parse); }

void test_system_memory_limit_sweep(void) { sweep(classify_system_parse); }

void test_has_faults(void) {
  TEST_ASSERT_FALSE(config_has_faults(NULL));
  TEST_ASSERT_FALSE(config_has_faults(&st));
  st.tagsSource = CONFIG_SOURCE_DEFAULTS;
  TEST_ASSERT_TRUE(config_has_faults(&st));
  config_status_reset(&st);
  st.systemSource = CONFIG_SOURCE_DEFAULTS;
  TEST_ASSERT_TRUE(config_has_faults(&st));
  config_status_reset(&st);
  config_status_add_fault(&st, "x");
  TEST_ASSERT_TRUE(config_has_faults(&st));
}

void test_status_reset_clears(void) {
  config_status_add_fault(&st, "x");
  st.fsMounted = true;
  st.tagsLoaded = 3;
  config_status_reset(&st);
  TEST_ASSERT_FALSE(st.fsMounted);
  TEST_ASSERT_EQUAL_UINT8(0, st.faultCount);
  TEST_ASSERT_EQUAL_UINT16(0, st.faultTotal);
  TEST_ASSERT_EQUAL_UINT16(0, st.tagsLoaded);
  TEST_ASSERT_EQUAL(CONFIG_SOURCE_FILE, st.systemSource);
  TEST_ASSERT_EQUAL(CONFIG_SOURCE_FILE, st.tagsSource);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_system_null_uses_defaults);
  RUN_TEST(test_system_empty_string_uses_defaults);
  RUN_TEST(test_system_corrupt_json_uses_defaults);
  RUN_TEST(test_system_root_array_uses_defaults);
  RUN_TEST(test_system_defaults_values);
  RUN_TEST(test_system_not_enough_memory_to_parse_uses_defaults);
  RUN_TEST(test_system_overlong_string_is_content_fault_not_memory);
  RUN_TEST(test_system_overlong_string_with_memory_limit_is_still_content);
  RUN_TEST(test_tags_overlong_string_is_content_fault_not_memory);
  RUN_TEST(test_memory_failure_flag_is_reset_per_parse);
  RUN_TEST(test_system_generous_memory_limit_still_parses);
  RUN_TEST(test_system_fallback_one_fault_with_reason);
  RUN_TEST(test_system_shipped_file_parses_without_faults);
  RUN_TEST(test_system_clean_session_default_true);
  RUN_TEST(test_system_clean_session_false_still_parsed);
  RUN_TEST(test_system_valid_full_file);
  RUN_TEST(test_system_empty_object_uses_defaults_without_faults);
  RUN_TEST(test_system_portal_empty_password_resets_credentials);
  RUN_TEST(test_system_portal_empty_username_resets_credentials);
  RUN_TEST(test_system_portal_both_empty_one_fault);
  RUN_TEST(test_system_portal_empty_password_only_field_keeps_default_username);
  RUN_TEST(test_system_portal_fault_reaches_hook_without_values);
  RUN_TEST(test_system_portal_valid_credentials_kept_without_fault);
  RUN_TEST(test_system_portal_missing_fields_keep_defaults_silently);
  RUN_TEST(test_system_portal_whitespace_password_is_kept);
  RUN_TEST(test_system_portal_wrong_type_password_single_fault);
  RUN_TEST(test_system_portal_too_long_username_and_empty_password_two_faults);
  RUN_TEST(test_system_for_save_empty_password_rejected_with_one_fault);
  RUN_TEST(test_system_for_save_both_empty_rejected_per_field);
  RUN_TEST(test_system_field_wrong_type_defaults_that_field);
  RUN_TEST(test_system_bool_wrong_type);
  RUN_TEST(test_system_port_zero_out_of_range);
  RUN_TEST(test_system_port_above_65535_out_of_range);
  RUN_TEST(test_system_port_65535_accepted);
  RUN_TEST(test_system_negative_and_fractional_out_of_range);
  RUN_TEST(test_system_zero_values_rejected);
  RUN_TEST(test_system_timeout_above_uint16_rejected);
  RUN_TEST(test_system_serial_modes);
  RUN_TEST(test_system_unknown_serial_defaults);
  RUN_TEST(test_system_section_not_object);
  RUN_TEST(test_system_string_too_long_defaults_and_hides_value);
  RUN_TEST(test_system_ssid_max_length_accepted);
  RUN_TEST(test_system_wifi_fault_texts_fit_unchanged);
  RUN_TEST(test_system_wifi_empty_ssid_kept_with_fault);
  RUN_TEST(test_system_wifi_empty_ssid_fault_reaches_hook);
  RUN_TEST(test_system_wifi_missing_ssid_keeps_default_without_fault);
  RUN_TEST(test_system_wifi_space_ssid_is_not_empty);
  RUN_TEST(test_system_wifi_ssid_wrong_type_no_station_off_fault);
  RUN_TEST(test_system_wifi_open_network_empty_password_valid);
  RUN_TEST(test_system_wifi_password_one_char_kept_with_fault);
  RUN_TEST(test_system_wifi_password_seven_chars_kept_with_fault);
  RUN_TEST(test_system_wifi_password_eight_chars_valid);
  RUN_TEST(test_system_wifi_password_63_and_64_chars_valid);
  RUN_TEST(test_system_wifi_password_65_chars_too_long_only);
  RUN_TEST(test_system_wifi_missing_password_keeps_default_without_fault);
  RUN_TEST(test_system_wifi_defaults_pass_checks);
  RUN_TEST(test_system_wifi_password_counts_bytes);
  RUN_TEST(test_system_wifi_empty_ssid_and_short_password_two_faults);
  RUN_TEST(test_system_wifi_reconnect_below_1000_defaults);
  RUN_TEST(test_system_wifi_reconnect_1000_accepted);
  RUN_TEST(test_system_for_save_empty_ssid_one_fault);
  RUN_TEST(test_system_for_save_short_password_rejected);
  RUN_TEST(test_system_for_save_open_network_and_valid_password_accepted);
  RUN_TEST(test_system_for_save_reconnect_below_1000_rejected);
  RUN_TEST(test_system_null_args_rejected);
  RUN_TEST(test_tags_null_gives_zero_tags);
  RUN_TEST(test_tags_empty_gives_zero_tags);
  RUN_TEST(test_tags_corrupt_gives_zero_tags);
  RUN_TEST(test_tags_root_object_gives_zero_tags);
  RUN_TEST(test_tags_empty_array_is_valid_zero_tags);
  RUN_TEST(test_tags_valid_list);
  RUN_TEST(test_tags_example_file_parses);
  RUN_TEST(test_tags_shipped_file_parses_without_faults);
  RUN_TEST(test_tags_not_enough_memory_to_parse_gives_zero_tags);
  RUN_TEST(test_tags_fallback_frees_list_one_fault);
  RUN_TEST(test_tags_omitted_quantity_derived_from_datatype);
  RUN_TEST(test_tags_word_orders_and_can_source);
  RUN_TEST(test_check_file_size);
  RUN_TEST(test_tags_missing_optional_fields_use_defaults);
  RUN_TEST(test_tags_skip_missing_datatype);
  RUN_TEST(test_tags_skip_unknown_datatype);
  RUN_TEST(test_tags_skip_datatype_wrong_type);
  RUN_TEST(test_tags_skip_modbus_without_modbus_object);
  RUN_TEST(test_tags_skip_default_source_without_modbus_object);
  RUN_TEST(test_tags_skip_slave_id_zero);
  RUN_TEST(test_tags_skip_slave_id_248);
  RUN_TEST(test_tags_skip_quantity_mismatch_uint32);
  RUN_TEST(test_tags_skip_quantity_mismatch_bool);
  RUN_TEST(test_tags_skip_quantity_zero_string);
  RUN_TEST(test_tags_skip_missing_topic);
  RUN_TEST(test_tags_skip_empty_topic);
  RUN_TEST(test_tags_skip_duplicate_tag_id_keeps_first);
  RUN_TEST(test_tags_skip_duplicate_topic_two_publish);
  RUN_TEST(test_tags_skip_duplicate_topic_publish_then_subscribe);
  RUN_TEST(test_tags_skip_duplicate_topic_subscribe_then_publish);
  RUN_TEST(test_tags_skip_duplicate_topic_two_subscribe);
  RUN_TEST(test_tags_topics_differing_in_case_or_suffix_are_kept);
  RUN_TEST(test_tags_duplicate_tag_id_and_topic_reports_tag_id);
  RUN_TEST(test_tags_skipped_tag_does_not_reserve_topic);
  RUN_TEST(test_tags_topic_hash_collision_is_not_a_duplicate);
  RUN_TEST(test_tags_duplicate_topics_among_many_tags);
  RUN_TEST(test_tags_topic_127_bytes_kept);
  RUN_TEST(test_tags_skip_topic_128_bytes);
  RUN_TEST(test_tags_topic_length_counted_in_bytes);
  RUN_TEST(test_tags_skip_topic_with_wildcard_anywhere);
  RUN_TEST(test_tags_normal_topics_kept);
  RUN_TEST(test_tags_topic_too_long_with_wildcard_reports_length);
  RUN_TEST(test_tags_invalid_topic_does_not_reserve_topic);
  RUN_TEST(test_tags_wildcard_fault_text_fits_with_max_tag_id);
  RUN_TEST(test_tags_skip_non_object_entry_by_index);
  RUN_TEST(test_tags_skip_missing_tag_id);
  RUN_TEST(test_tags_skip_tag_id_string);
  RUN_TEST(test_tags_skip_tag_id_negative);
  RUN_TEST(test_tags_skip_tag_id_fractional);
  RUN_TEST(test_tags_skip_tag_id_above_uint32);
  RUN_TEST(test_tags_skip_tag_id_bool);
  RUN_TEST(test_tags_tag_id_max_accepted);
  RUN_TEST(test_tags_skip_tag_id_max_plus_one);
  RUN_TEST(test_tags_skip_tag_id_max_uint32);
  RUN_TEST(test_tags_tag_id_too_large_fault_exact_text);
  RUN_TEST(test_tags_tag_id_zero_accepted);
  RUN_TEST(test_tags_skip_explicit_quantity_mismatch_still_skipped);
  RUN_TEST(test_tags_skip_address_out_of_range);
  RUN_TEST(test_tags_quantity_rules_per_type);
  RUN_TEST(test_tags_non_modbus_source_needs_no_modbus_object);
  RUN_TEST(test_tags_unknown_enums_keep_default_with_fault);
  RUN_TEST(test_tags_accept_retained_absent_is_false);
  RUN_TEST(test_tags_accept_retained_null_is_false);
  RUN_TEST(test_tags_accept_retained_true_and_false_parsed);
  RUN_TEST(test_tags_accept_retained_on_publish_tag_kept_without_fault);
  RUN_TEST(test_tags_skip_accept_retained_string);
  RUN_TEST(test_tags_skip_accept_retained_number);
  RUN_TEST(test_tags_skip_accept_retained_zero);
  RUN_TEST(test_tags_skip_accept_retained_object);
  RUN_TEST(test_tags_skip_accept_retained_array);
  RUN_TEST(test_tags_accept_retained_fault_exact_text);
  RUN_TEST(test_tags_all_invalid_gives_zero_tags);
  RUN_TEST(test_tags_strings_are_owned_copies);
  RUN_TEST(test_tags_null_args_rejected);
  RUN_TEST(test_faults_cap_at_max_while_total_counts);
  RUN_TEST(test_faults_are_nul_terminated_and_fit);
  RUN_TEST(test_faults_from_parsers_fit);
  RUN_TEST(test_file_fault_kept_when_list_full);
  RUN_TEST(test_file_faults_never_displace_each_other);
  RUN_TEST(test_file_fault_appends_when_room);
  RUN_TEST(test_fault_is_file_level);
  RUN_TEST(test_tags_memory_limit_sweep);
  RUN_TEST(test_system_memory_limit_sweep);
  RUN_TEST(test_has_faults);
  RUN_TEST(test_status_reset_clears);
  return UNITY_END();
}
