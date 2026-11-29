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

static void count_hook(const char*) { hookCalls++; }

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
  TEST_ASSERT_EQUAL_STRING("1234", sys.wifi.password);
  TEST_ASSERT_TRUE(sys.wifi.autoReconnect);
  TEST_ASSERT_EQUAL_UINT32(20000, sys.wifi.reconnectTimeoutMs);

  TEST_ASSERT_EQUAL_STRING("www.abcd.com", sys.mqtt.broker);
  TEST_ASSERT_EQUAL_UINT16(1883, sys.mqtt.port);
  TEST_ASSERT_EQUAL_STRING("abcd", sys.mqtt.username);
  TEST_ASSERT_EQUAL_STRING("1234", sys.mqtt.password);
  TEST_ASSERT_EQUAL_STRING("abcd", sys.mqtt.clientId);
  TEST_ASSERT_FALSE(sys.mqtt.secure);
  TEST_ASSERT_FALSE(sys.mqtt.cleanSession);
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
}

// ------------------------------------------------------------ system: content

static const char* FULL_SYSTEM =
    "{\"wifi\":{\"ssid\":\"plant\",\"password\":\"wpass\",\"autoReconnect\":false,"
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
  TEST_ASSERT_EQUAL_STRING("wpass", sys.wifi.password);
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
  TEST_ASSERT_EQUAL_STRING("1234", sys.wifi.password);
  TEST_ASSERT_EQUAL_UINT16(2, st.faultTotal);
  TEST_ASSERT_TRUE(fault_contains("wifi.password too long"));
  TEST_ASSERT_FALSE(fault_contains("TOPSECRET"));
}

void test_system_ssid_max_length_accepted(void) {
  parse_sys("{\"wifi\":{\"ssid\":\"SSIDSSIDSSIDSSIDSSIDSSIDSSIDSSID\"}}");
  TEST_ASSERT_EQUAL_STRING("SSIDSSIDSSIDSSIDSSIDSSIDSSIDSSID", sys.wifi.ssid);
  TEST_ASSERT_EQUAL_UINT16(0, st.faultTotal);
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

void test_tags_tag_id_max_uint32_accepted(void) {
  TEST_ASSERT_EQUAL(SYS_OK, parse_tags("[{\"tagId\":4294967295,\"topic\":\"x\","
                                       "\"dataType\":\"TAG_BOOL\",\"modbus\":{}}]"));
  TEST_ASSERT_EQUAL_UINT16(1, list.count);
  TEST_ASSERT_EQUAL_UINT32(4294967295UL, list.tags[0].tagId);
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
  RUN_TEST(test_system_generous_memory_limit_still_parses);
  RUN_TEST(test_system_fallback_one_fault_with_reason);
  RUN_TEST(test_system_shipped_file_parses_without_faults);
  RUN_TEST(test_system_valid_full_file);
  RUN_TEST(test_system_empty_object_uses_defaults_without_faults);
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
  RUN_TEST(test_tags_skip_non_object_entry_by_index);
  RUN_TEST(test_tags_skip_missing_tag_id);
  RUN_TEST(test_tags_skip_tag_id_string);
  RUN_TEST(test_tags_skip_tag_id_negative);
  RUN_TEST(test_tags_skip_tag_id_fractional);
  RUN_TEST(test_tags_skip_tag_id_above_uint32);
  RUN_TEST(test_tags_skip_tag_id_bool);
  RUN_TEST(test_tags_tag_id_max_uint32_accepted);
  RUN_TEST(test_tags_skip_explicit_quantity_mismatch_still_skipped);
  RUN_TEST(test_tags_skip_address_out_of_range);
  RUN_TEST(test_tags_quantity_rules_per_type);
  RUN_TEST(test_tags_non_modbus_source_needs_no_modbus_object);
  RUN_TEST(test_tags_unknown_enums_keep_default_with_fault);
  RUN_TEST(test_tags_all_invalid_gives_zero_tags);
  RUN_TEST(test_tags_strings_are_owned_copies);
  RUN_TEST(test_tags_null_args_rejected);
  RUN_TEST(test_faults_cap_at_max_while_total_counts);
  RUN_TEST(test_faults_are_nul_terminated_and_fit);
  RUN_TEST(test_faults_from_parsers_fit);
  RUN_TEST(test_has_faults);
  RUN_TEST(test_status_reset_clears);
  return UNITY_END();
}
