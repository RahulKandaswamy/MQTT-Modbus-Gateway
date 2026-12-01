// Host-side unit tests for the /api/system fault objects (web_status).
// Run with:  pio test -e native -f test_web_status

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unity.h>

#include <ArduinoJson.h>

#include "web_status.h"

static config_status_t gCfg;
static system_boot_status_t gBoot;
static JsonDocument gDoc;
static char gOut[4096];

static void cfg_ok(void) {
  memset(&gCfg, 0, sizeof(gCfg));
  gCfg.fsMounted = true;
  gCfg.systemSource = CONFIG_SOURCE_FILE;
  gCfg.tagsSource = CONFIG_SOURCE_FILE;
  gCfg.tagsLoaded = 12;
}

static void cfg_add(const char* msg) {
  if (gCfg.faultCount < CONFIG_MAX_FAULTS) {
    snprintf(gCfg.faults[gCfg.faultCount], CONFIG_FAULT_MSG_LEN, "%s", msg);
    gCfg.faultCount++;
  }
  gCfg.faultTotal++;
}

static void boot_ok(void) { memset(&gBoot, 0, sizeof(gBoot)); }

static void boot_add(const char* step, sys_status_t status, bool skipped) {
  system_boot_fault_t* f = &gBoot.faults[gBoot.faultCount];
  snprintf(f->step, SYSTEM_BOOT_STEP_NAME_LEN, "%s", step);
  f->status = status;
  f->skipped = skipped;
  gBoot.faultCount++;
  gBoot.faultTotal++;
  gBoot.degraded = true;
}

// Builds {config, boot} into gDoc, serializes it into gOut, parses it back
// into gDoc (so every check below also proves the output is valid JSON).
// Returns the serialized length.
static size_t build(bool complete) {
  gDoc.clear();
  JsonObject root = gDoc.to<JsonObject>();
  web_status_add_config(root, &gCfg);
  web_status_add_boot(root, &gBoot, complete);
  TEST_ASSERT_FALSE(gDoc.overflowed());
  size_t len = measureJson(gDoc);
  TEST_ASSERT_LESS_THAN(sizeof(gOut), len);
  TEST_ASSERT_EQUAL(len, serializeJson(gDoc, gOut, sizeof(gOut)));
  JsonDocument parsed;
  TEST_ASSERT_TRUE(deserializeJson(parsed, (const char*)gOut) == DeserializationError::Ok);
  gDoc = parsed;
  return len;
}

void setUp(void) {
  cfg_ok();
  boot_ok();
}
void tearDown(void) {}

// ------------------------------------------------------------------ config

void test_all_ok_exact_shape(void) {
  build(true);
  TEST_ASSERT_EQUAL_STRING(
      "{\"config\":{\"ok\":true,\"fsMounted\":true,\"fsFormatted\":false,\"system\":\"file\",\"tags\":\"file\","
      "\"systemFromBackup\":false,\"tagsFromBackup\":false,\"tagsLoaded\":12,\"tagsSkipped\":0,\"faultTotal\":0,\"faults\":[]},"
      "\"boot\":{\"complete\":true,\"degraded\":false,\"recoveryFailed\":false,"
      "\"faultTotal\":0,\"faults\":[]}}",
      gOut);
}

void test_config_system_defaults_and_tag_faults(void) {
  gCfg.systemSource = CONFIG_SOURCE_DEFAULTS;
  gCfg.tagsLoaded = 10;
  gCfg.tagsSkipped = 2;
  cfg_add("system_config.json: InvalidInput, defaults used");
  cfg_add("tag[3]: unknown dataType, skipped");
  cfg_add("tag 7: duplicate tagId, skipped");
  build(true);

  JsonObject c = gDoc["config"];
  TEST_ASSERT_FALSE(c["ok"].as<bool>());
  TEST_ASSERT_TRUE(c["fsMounted"].as<bool>());
  TEST_ASSERT_EQUAL_STRING("defaults", c["system"].as<const char*>());
  TEST_ASSERT_EQUAL_STRING("file", c["tags"].as<const char*>());
  TEST_ASSERT_EQUAL(10, c["tagsLoaded"].as<int>());
  TEST_ASSERT_EQUAL(2, c["tagsSkipped"].as<int>());
  TEST_ASSERT_EQUAL(3, c["faultTotal"].as<int>());
  JsonArray f = c["faults"];
  TEST_ASSERT_EQUAL(3, f.size());
  TEST_ASSERT_EQUAL_STRING("system_config.json: InvalidInput, defaults used", f[0].as<const char*>());
  TEST_ASSERT_EQUAL_STRING("tag[3]: unknown dataType, skipped", f[1].as<const char*>());
  TEST_ASSERT_EQUAL_STRING("tag 7: duplicate tagId, skipped", f[2].as<const char*>());
}

void test_config_tag_fault_only_is_not_ok(void) {
  gCfg.tagsSkipped = 1;
  cfg_add("tag[3]: unknown dataType, skipped");
  build(true);
  TEST_ASSERT_FALSE(gDoc["config"]["ok"].as<bool>());
  TEST_ASSERT_EQUAL_STRING("file", gDoc["config"]["system"].as<const char*>());
}

void test_config_fs_not_mounted(void) {
  gCfg.fsMounted = false;
  gCfg.systemSource = CONFIG_SOURCE_DEFAULTS;
  gCfg.tagsSource = CONFIG_SOURCE_DEFAULTS;
  gCfg.tagsLoaded = 0;
  cfg_add("LittleFS mount failed");
  build(true);

  JsonObject c = gDoc["config"];
  TEST_ASSERT_FALSE(c["ok"].as<bool>());
  TEST_ASSERT_FALSE(c["fsMounted"].as<bool>());
  TEST_ASSERT_EQUAL_STRING("defaults", c["system"].as<const char*>());
  TEST_ASSERT_EQUAL_STRING("defaults", c["tags"].as<const char*>());
  TEST_ASSERT_EQUAL(0, c["tagsLoaded"].as<int>());
  TEST_ASSERT_EQUAL(1, c["faults"].size());
  TEST_ASSERT_EQUAL_STRING("LittleFS mount failed", c["faults"][0].as<const char*>());
}

// ISS-029: the filesystem was unreadable and formatted at this boot.
void test_config_fs_formatted_is_reported(void) {
  gCfg.fsFormatted = true;
  gCfg.systemSource = CONFIG_SOURCE_DEFAULTS;
  gCfg.tagsSource = CONFIG_SOURCE_DEFAULTS;
  gCfg.tagsLoaded = 0;
  cfg_add("LittleFS unreadable, formatted (config lost)");
  build(true);

  JsonObject c = gDoc["config"];
  TEST_ASSERT_TRUE(c["fsFormatted"].is<bool>());
  TEST_ASSERT_TRUE(c["fsFormatted"].as<bool>());
  TEST_ASSERT_TRUE(c["fsMounted"].as<bool>());
  TEST_ASSERT_FALSE(c["ok"].as<bool>());
  TEST_ASSERT_EQUAL_STRING("LittleFS unreadable, formatted (config lost)",
                           c["faults"][0].as<const char*>());
}

// Formatted but the mount after the format failed: both flags as they are.
void test_config_fs_formatted_and_not_mounted(void) {
  gCfg.fsFormatted = true;
  gCfg.fsMounted = false;
  cfg_add("LittleFS mount failed");
  build(true);
  TEST_ASSERT_TRUE(gDoc["config"]["fsFormatted"].as<bool>());
  TEST_ASSERT_FALSE(gDoc["config"]["fsMounted"].as<bool>());
}

// Formatted with no fault message recorded: still not ok (config_has_faults).
void test_config_fs_formatted_without_message_is_not_ok(void) {
  gCfg.fsFormatted = true;
  build(true);
  TEST_ASSERT_TRUE(gDoc["config"]["fsFormatted"].as<bool>());
  TEST_ASSERT_FALSE(gDoc["config"]["ok"].as<bool>());
}

void test_config_loaded_from_backup_flags(void) {
  gCfg.systemFromBackup = true;
  cfg_add("system_config.json: InvalidInput, backup used");
  build(true);
  JsonObject c = gDoc["config"];
  TEST_ASSERT_TRUE(c["systemFromBackup"].is<bool>());
  TEST_ASSERT_TRUE(c["systemFromBackup"].as<bool>());
  TEST_ASSERT_TRUE(c["tagsFromBackup"].is<bool>());
  TEST_ASSERT_FALSE(c["tagsFromBackup"].as<bool>());
  TEST_ASSERT_EQUAL_STRING("file", c["system"].as<const char*>());
  TEST_ASSERT_FALSE(c["ok"].as<bool>());

  gCfg.systemFromBackup = false;
  gCfg.tagsFromBackup = true;
  build(true);
  TEST_ASSERT_FALSE(gDoc["config"]["systemFromBackup"].as<bool>());
  TEST_ASSERT_TRUE(gDoc["config"]["tagsFromBackup"].as<bool>());
}

void test_config_defaults_without_messages_is_not_ok(void) {
  gCfg.tagsSource = CONFIG_SOURCE_DEFAULTS;  // no message recorded
  build(true);
  TEST_ASSERT_FALSE(gDoc["config"]["ok"].as<bool>());
  TEST_ASSERT_EQUAL(0, gDoc["config"]["faults"].size());
}

void test_config_eight_stored_faults_total_above_cap(void) {
  char msg[CONFIG_FAULT_MSG_LEN];
  for (int i = 0; i < 20; i++) {
    snprintf(msg, sizeof(msg), "tag[%d]: invalid tagId, skipped", i);
    cfg_add(msg);
  }
  gCfg.tagsSkipped = 20;
  build(true);

  JsonObject c = gDoc["config"];
  TEST_ASSERT_EQUAL(20, c["faultTotal"].as<int>());
  JsonArray f = c["faults"];
  TEST_ASSERT_EQUAL(CONFIG_MAX_FAULTS, f.size());
  TEST_ASSERT_EQUAL_STRING("tag[0]: invalid tagId, skipped", f[0].as<const char*>());
  TEST_ASSERT_EQUAL_STRING("tag[7]: invalid tagId, skipped", f[7].as<const char*>());
}

void test_config_fault_count_above_cap_is_clamped(void) {
  for (int i = 0; i < CONFIG_MAX_FAULTS; i++) cfg_add("x");
  gCfg.faultCount = 200;  // corrupt count must not read past faults[]
  build(true);
  TEST_ASSERT_EQUAL(CONFIG_MAX_FAULTS, gDoc["config"]["faults"].size());
}

void test_config_unterminated_and_nonprintable_message_is_safe(void) {
  cfg_add("x");
  memset(gCfg.faults[0], 'A', CONFIG_FAULT_MSG_LEN);  // no NUL in the buffer
  gCfg.faults[0][1] = '\n';
  gCfg.faults[0][2] = (char)0xC3;
  gCfg.faults[0][3] = '"';
  build(true);

  const char* m = gDoc["config"]["faults"][0];
  TEST_ASSERT_EQUAL(CONFIG_FAULT_MSG_LEN - 1, strlen(m));
  TEST_ASSERT_EQUAL_STRING_LEN("A??\"A", m, 5);
}

void test_config_message_is_copied_not_referenced(void) {
  cfg_add("tag[1]: missing tagId, skipped");
  gDoc.clear();
  JsonObject root = gDoc.to<JsonObject>();
  web_status_add_config(root, &gCfg);
  memset(gCfg.faults[0], 'Z', 8);  // change the source after building
  TEST_ASSERT_EQUAL_STRING("tag[1]: missing tagId, skipped",
                           gDoc["config"]["faults"][0].as<const char*>());
}

// -------------------------------------------------------------------- boot

void test_boot_degraded_with_failed_and_skipped_steps(void) {
  boot_add("modbus init", SYS_ERR_NO_MEMORY, false);
  boot_add("acquisition start", SYS_ERR_INVALID_STATE, true);
  boot_add("wifi init", SYS_ERR_FAIL, false);
  gBoot.recoveryFailed = true;
  build(true);

  JsonObject b = gDoc["boot"];
  TEST_ASSERT_TRUE(b["complete"].as<bool>());
  TEST_ASSERT_TRUE(b["degraded"].as<bool>());
  TEST_ASSERT_TRUE(b["recoveryFailed"].as<bool>());
  TEST_ASSERT_EQUAL(3, b["faultTotal"].as<int>());
  JsonArray f = b["faults"];
  TEST_ASSERT_EQUAL(3, f.size());
  TEST_ASSERT_EQUAL_STRING("modbus init", f[0]["step"].as<const char*>());
  TEST_ASSERT_EQUAL(5, f[0]["status"].as<int>());
  TEST_ASSERT_FALSE(f[0]["skipped"].as<bool>());
  TEST_ASSERT_EQUAL_STRING("no_memory", f[0]["error"].as<const char*>());
  TEST_ASSERT_EQUAL_STRING("acquisition start", f[1]["step"].as<const char*>());
  TEST_ASSERT_EQUAL(3, f[1]["status"].as<int>());
  TEST_ASSERT_TRUE(f[1]["skipped"].as<bool>());
  TEST_ASSERT_EQUAL_STRING("invalid_state", f[1]["error"].as<const char*>());
  TEST_ASSERT_EQUAL_STRING("fail", f[2]["error"].as<const char*>());
}

void test_boot_entry_exact_shape(void) {
  boot_add("modbus init", SYS_ERR_NO_MEMORY, false);
  gDoc.clear();
  JsonObject root = gDoc.to<JsonObject>();
  web_status_add_boot(root, &gBoot, true);
  serializeJson(gDoc, gOut, sizeof(gOut));
  TEST_ASSERT_EQUAL_STRING(
      "{\"boot\":{\"complete\":true,\"degraded\":true,\"recoveryFailed\":false,\"faultTotal\":1,"
      "\"faults\":[{\"step\":\"modbus init\",\"status\":5,\"skipped\":false,\"error\":\"no_memory\"}]}}",
      gOut);
}

void test_boot_not_complete_uses_only_entries_below_count(void) {
  boot_add("wifi init", SYS_ERR_FAIL, false);
  boot_add("mqtt init", SYS_ERR_TIMEOUT, false);
  // Writer is mid-way: entry 2 partly written, count not yet published,
  // flags and total already ahead.
  snprintf(gBoot.faults[2].step, SYSTEM_BOOT_STEP_NAME_LEN, "half-written");
  gBoot.faults[2].status = SYS_ERR_BUSY;
  gBoot.faultTotal = 3;
  build(false);

  JsonObject b = gDoc["boot"];
  TEST_ASSERT_FALSE(b["complete"].as<bool>());
  TEST_ASSERT_TRUE(b["degraded"].as<bool>());
  TEST_ASSERT_EQUAL(3, b["faultTotal"].as<int>());
  JsonArray f = b["faults"];
  TEST_ASSERT_EQUAL(2, f.size());
  TEST_ASSERT_EQUAL_STRING("wifi init", f[0]["step"].as<const char*>());
  TEST_ASSERT_EQUAL_STRING("mqtt init", f[1]["step"].as<const char*>());
  TEST_ASSERT_EQUAL_STRING("timeout", f[1]["error"].as<const char*>());
}

void test_boot_fault_count_above_cap_is_clamped(void) {
  for (int i = 0; i < SYSTEM_MAX_BOOT_FAULTS; i++) boot_add("s", SYS_ERR_FAIL, false);
  gBoot.faultCount = 250;
  gBoot.faultTotal = 255;
  build(true);
  TEST_ASSERT_EQUAL(SYSTEM_MAX_BOOT_FAULTS, gDoc["boot"]["faults"].size());
  TEST_ASSERT_EQUAL(255, gDoc["boot"]["faultTotal"].as<int>());
}

void test_boot_unknown_status_maps_to_unknown(void) {
  boot_add("custom", (sys_status_t)99, false);
  build(true);
  JsonObject e = gDoc["boot"]["faults"][0];
  TEST_ASSERT_EQUAL(99, e["status"].as<int>());
  TEST_ASSERT_EQUAL_STRING("unknown", e["error"].as<const char*>());
}

void test_error_name_mapping_every_value(void) {
  TEST_ASSERT_EQUAL_STRING("ok", web_status_error_name(SYS_OK));
  TEST_ASSERT_EQUAL_STRING("fail", web_status_error_name(SYS_ERR_FAIL));
  TEST_ASSERT_EQUAL_STRING("invalid_param", web_status_error_name(SYS_ERR_INVALID_PARAM));
  TEST_ASSERT_EQUAL_STRING("invalid_state", web_status_error_name(SYS_ERR_INVALID_STATE));
  TEST_ASSERT_EQUAL_STRING("not_found", web_status_error_name(SYS_ERR_NOT_FOUND));
  TEST_ASSERT_EQUAL_STRING("no_memory", web_status_error_name(SYS_ERR_NO_MEMORY));
  TEST_ASSERT_EQUAL_STRING("timeout", web_status_error_name(SYS_ERR_TIMEOUT));
  TEST_ASSERT_EQUAL_STRING("busy", web_status_error_name(SYS_ERR_BUSY));
  TEST_ASSERT_EQUAL_STRING("unknown", web_status_error_name((sys_status_t)8));
}

// -------------------------------------------------------------- null input

void test_null_status_adds_nothing(void) {
  gDoc.clear();
  JsonObject root = gDoc.to<JsonObject>();
  web_status_add_config(root, NULL);
  web_status_add_boot(root, NULL, true);
  TEST_ASSERT_EQUAL(0, root.size());
}

void test_existing_fields_are_kept(void) {
  gDoc.clear();
  JsonObject root = gDoc.to<JsonObject>();
  root["fwVersion"] = "1.2.3";
  web_status_add_config(root, &gCfg);
  web_status_add_boot(root, &gBoot, true);
  TEST_ASSERT_EQUAL(3, root.size());
  TEST_ASSERT_EQUAL_STRING("1.2.3", root["fwVersion"].as<const char*>());
}

// ------------------------------------------------------------ worst case size

static void fill_worst_case(sys_status_t bootStatus) {
  memset(&gCfg, 0, sizeof(gCfg));
  gCfg.fsMounted = false;
  gCfg.systemSource = CONFIG_SOURCE_DEFAULTS;
  gCfg.tagsSource = CONFIG_SOURCE_DEFAULTS;
  gCfg.tagsLoaded = 65535;
  gCfg.tagsSkipped = 65535;
  gCfg.faultTotal = 65535;
  gCfg.faultCount = CONFIG_MAX_FAULTS;
  for (int i = 0; i < CONFIG_MAX_FAULTS; i++) {
    memset(gCfg.faults[i], '"', CONFIG_FAULT_MSG_LEN - 1);  // each escaped to 2 bytes
    gCfg.faults[i][CONFIG_FAULT_MSG_LEN - 1] = '\0';
  }
  memset(&gBoot, 0, sizeof(gBoot));
  gBoot.degraded = true;
  gBoot.recoveryFailed = true;
  gBoot.faultTotal = 255;
  gBoot.faultCount = SYSTEM_MAX_BOOT_FAULTS;
  for (int i = 0; i < SYSTEM_MAX_BOOT_FAULTS; i++) {
    memset(gBoot.faults[i].step, '\\', SYSTEM_BOOT_STEP_NAME_LEN - 1);
    gBoot.faults[i].step[SYSTEM_BOOT_STEP_NAME_LEN - 1] = '\0';
    gBoot.faults[i].status = bootStatus;
    gBoot.faults[i].skipped = false;
  }
}

void test_max_size_fits_budget_longest_error_name(void) {
  fill_worst_case(SYS_ERR_INVALID_PARAM);
  size_t len = build(false);
  TEST_ASSERT_LESS_OR_EQUAL(WEB_STATUS_JSON_MAX_LEN + 2, len);  // + enclosing braces
  char m[48];
  snprintf(m, sizeof(m), "worst case %u bytes", (unsigned)(len - 2));
  TEST_MESSAGE(m);
  TEST_ASSERT_EQUAL(CONFIG_MAX_FAULTS, gDoc["config"]["faults"].size());
  TEST_ASSERT_EQUAL(SYSTEM_MAX_BOOT_FAULTS, gDoc["boot"]["faults"].size());
  TEST_ASSERT_EQUAL(CONFIG_FAULT_MSG_LEN - 1, strlen(gDoc["config"]["faults"][7].as<const char*>()));
}

void test_max_size_fits_budget_widest_status_number(void) {
  int32_t widest = INT32_MIN;  // "-2147483648": widest decimal of a 32-bit value
  fill_worst_case(SYS_OK);
  for (int i = 0; i < SYSTEM_MAX_BOOT_FAULTS; i++) {
    memcpy(&gBoot.faults[i].status, &widest, sizeof(widest));
  }
  size_t len = build(false);
  TEST_ASSERT_LESS_OR_EQUAL(WEB_STATUS_JSON_MAX_LEN + 2, len);
  TEST_ASSERT_EQUAL_STRING("unknown", gDoc["boot"]["faults"][0]["error"].as<const char*>());
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_all_ok_exact_shape);
  RUN_TEST(test_config_system_defaults_and_tag_faults);
  RUN_TEST(test_config_tag_fault_only_is_not_ok);
  RUN_TEST(test_config_fs_not_mounted);
  RUN_TEST(test_config_fs_formatted_is_reported);
  RUN_TEST(test_config_fs_formatted_and_not_mounted);
  RUN_TEST(test_config_fs_formatted_without_message_is_not_ok);
  RUN_TEST(test_config_loaded_from_backup_flags);
  RUN_TEST(test_config_defaults_without_messages_is_not_ok);
  RUN_TEST(test_config_eight_stored_faults_total_above_cap);
  RUN_TEST(test_config_fault_count_above_cap_is_clamped);
  RUN_TEST(test_config_unterminated_and_nonprintable_message_is_safe);
  RUN_TEST(test_config_message_is_copied_not_referenced);
  RUN_TEST(test_boot_degraded_with_failed_and_skipped_steps);
  RUN_TEST(test_boot_entry_exact_shape);
  RUN_TEST(test_boot_not_complete_uses_only_entries_below_count);
  RUN_TEST(test_boot_fault_count_above_cap_is_clamped);
  RUN_TEST(test_boot_unknown_status_maps_to_unknown);
  RUN_TEST(test_error_name_mapping_every_value);
  RUN_TEST(test_null_status_adds_nothing);
  RUN_TEST(test_existing_fields_are_kept);
  RUN_TEST(test_max_size_fits_budget_longest_error_name);
  RUN_TEST(test_max_size_fits_budget_widest_status_number);
  return UNITY_END();
}
