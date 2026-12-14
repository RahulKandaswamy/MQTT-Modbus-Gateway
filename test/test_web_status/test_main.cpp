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
      "\"faultTotal\":0,\"safeMode\":false,\"notRunTotal\":0,\"faults\":[]}}",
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
      "\"safeMode\":false,\"notRunTotal\":0,\"faults\":[{\"step\":\"modbus init\",\"status\":5,\"skipped\":false,\"error\":\"no_memory\"}]}}",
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
  gBoot.safeMode = false;  // "false" is one byte wider than "true"
  gBoot.notRunTotal = 255;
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

// ---------------------------------------------------------- boot safe mode

void test_boot_safe_mode_and_not_run_total(void) {
  gBoot.safeMode = true;
  gBoot.notRunTotal = 9;
  build(true);
  JsonObject b = gDoc["boot"];
  TEST_ASSERT_TRUE(b["safeMode"].is<bool>());
  TEST_ASSERT_TRUE(b["safeMode"].as<bool>());
  TEST_ASSERT_EQUAL(9, b["notRunTotal"].as<int>());
  // Kept-back FIELD steps are not faults.
  TEST_ASSERT_FALSE(b["degraded"].as<bool>());
  TEST_ASSERT_EQUAL(0, b["faults"].size());
}

// ------------------------------------------------------------------ health

static system_health_snapshot_t gHealth;
static system_monitor_status_t gMon;

// A normal boot after a planned restart from the portal.
static void health_normal(void) {
  memset(&gHealth, 0, sizeof(gHealth));
  gHealth.initialized = true;
  gHealth.resetReason = SYSTEM_RESET_SW;
  gHealth.resetClass = SYSTEM_RESET_CLASS_PLANNED;
  gHealth.note.valid = true;
  gHealth.note.cause = SYSTEM_RESTART_PLANNED;
  gHealth.note.uptimeSec = 3600;
  snprintf(gHealth.note.detail, sizeof(gHealth.note.detail), "web reboot");
  gHealth.record.bootCount = 12;
  gHealth.recordSource = SYSTEM_HEALTH_SRC_NVS;
  gHealth.storageOk = true;
  gHealth.stableReached = true;
}

// Third crash in a row: the health watchdog restarted for "acquisition".
static void health_safe_mode(void) {
  memset(&gHealth, 0, sizeof(gHealth));
  gHealth.initialized = true;
  gHealth.resetReason = SYSTEM_RESET_SW;
  gHealth.resetClass = SYSTEM_RESET_CLASS_CRASH;
  gHealth.note.valid = true;
  gHealth.note.cause = SYSTEM_RESTART_HEALTH_WATCHDOG;
  gHealth.note.uptimeSec = 95;
  snprintf(gHealth.note.detail, sizeof(gHealth.note.detail), "acquisition");
  gHealth.record.bootCount = 20;
  gHealth.record.crashCount = 3;
  gHealth.record.brownoutCount = 1;
  gHealth.record.crashStreak = 3;
  gHealth.record.lastCrash.uptimeSec = 95;
  gHealth.record.lastCrash.bootCount = 19;
  gHealth.record.lastCrash.resetReason = SYSTEM_RESET_SW;
  gHealth.record.lastCrash.noteCause = SYSTEM_RESTART_HEALTH_WATCHDOG;
  snprintf(gHealth.record.lastCrash.detail, sizeof(gHealth.record.lastCrash.detail),
           "acquisition");
  gHealth.storageOk = true;
  gHealth.safeMode = true;
  snprintf(gHealth.safeModeReason, sizeof(gHealth.safeModeReason),
           "3 crashes in a row, last: task watchdog (acquisition)");
}

static void mon_ok(void) {
  memset(&gMon, 0, sizeof(gMon));
  gMon.started = true;
  gMon.hwWdtOk = true;
  gMon.hwWdtTimeoutS = SYSTEM_HW_WDT_TIMEOUT_S;
  gMon.idle1Watched = true;
  gMon.watchCount = 7;
  gMon.stackMinFreeBytes = 2412;
}

// Builds {health, watchdog, logDropped} like build() (serialized, parsed back).
static size_t build_health(uint64_t uptimeMs, uint32_t logDropped) {
  gDoc.clear();
  JsonObject root = gDoc.to<JsonObject>();
  web_status_add_health(root, &gHealth, uptimeMs);
  web_status_add_watchdog(root, &gMon, logDropped);
  TEST_ASSERT_FALSE(gDoc.overflowed());
  size_t len = measureJson(gDoc);
  TEST_ASSERT_LESS_THAN(sizeof(gOut), len);
  TEST_ASSERT_EQUAL(len, serializeJson(gDoc, gOut, sizeof(gOut)));
  JsonDocument parsed;
  TEST_ASSERT_TRUE(deserializeJson(parsed, (const char*)gOut) == DeserializationError::Ok);
  gDoc = parsed;
  return len;
}

void test_health_normal_boot_exact_shape(void) {
  health_normal();
  mon_ok();
  build_health(700000, 0);
  TEST_ASSERT_EQUAL_STRING(
      "{\"health\":{\"initialized\":true,\"resetReason\":\"software\",\"resetClass\":\"planned\","
      "\"restartNote\":{\"cause\":\"planned\",\"detail\":\"web reboot\",\"uptimeS\":3600},"
      "\"bootCount\":12,\"crashCount\":0,\"brownoutCount\":0,\"crashStreak\":0,"
      "\"safeMode\":{\"active\":false,\"reason\":\"\",\"retryInS\":0,"
      "\"configDefaults\":false,\"configDefaultsReason\":\"\",\"streakLowered\":false},"
      "\"stable\":true,\"storageOk\":true,\"recordReset\":false},"
      "\"watchdog\":{\"running\":true,\"hwWdtOk\":true,\"hwWdtTimeoutS\":10,\"idle1Watched\":true,"
      "\"watchCount\":7,\"stackMinFreeBytes\":2412},"
      "\"logDropped\":0}",
      gOut);
}

// ADR 0022: fifth crash in a row, safe mode on built-in defaults.
static void health_defaults_boot(uint8_t streak) {
  health_safe_mode();
  gHealth.record.crashCount = streak;
  gHealth.record.crashStreak = streak;
  gHealth.configDefaults = true;
  snprintf(gHealth.safeModeReason, sizeof(gHealth.safeModeReason),
           "%u crashes in a row, last: panic", (unsigned)streak);
}

void test_health_defaults_boot_exact_safe_mode_shape(void) {
  health_defaults_boot(5);
  mon_ok();
  build_health(0, 0);
  char safeMode[512];
  serializeJson(gDoc["health"]["safeMode"], safeMode, sizeof(safeMode));
  TEST_ASSERT_EQUAL_STRING(
      "{\"active\":true,\"reason\":\"5 crashes in a row, last: panic\",\"retryInS\":3600,"
      "\"configDefaults\":true,"
      "\"configDefaultsReason\":\"5 crashes in a row, also in safe mode: configuration files "
      "ignored, built-in defaults\","
      "\"streakLowered\":false}",
      safeMode);
}

void test_health_defaults_reason_uses_crash_streak(void) {
  health_defaults_boot(17);
  build_health(0, 0);
  char expect[SYSTEM_HEALTH_DEFAULTS_REASON_LEN];
  system_health_defaults_reason(17, expect, sizeof(expect));
  TEST_ASSERT_EQUAL_STRING(expect,
                           gDoc["health"]["safeMode"]["configDefaultsReason"].as<const char*>());
  TEST_ASSERT_EQUAL(0, strncmp("17 crashes in a row",
                               gDoc["health"]["safeMode"]["configDefaultsReason"].as<const char*>(),
                               19));
}

void test_health_defaults_reason_widest_streak_not_truncated(void) {
  health_defaults_boot(255);
  build_health(0, 0);
  const char* reason = gDoc["health"]["safeMode"]["configDefaultsReason"];
  TEST_ASSERT_EQUAL_STRING(
      "255 crashes in a row, also in safe mode: configuration files ignored, built-in defaults",
      reason);
  TEST_ASSERT_LESS_THAN(SYSTEM_HEALTH_DEFAULTS_REASON_LEN, strlen(reason) + 1);
}

void test_health_defaults_reason_empty_when_not_defaults(void) {
  health_safe_mode();  // ordinary safe mode (streak 3)
  build_health(0, 0);
  JsonObject sm = gDoc["health"]["safeMode"];
  TEST_ASSERT_TRUE(sm["configDefaults"].is<bool>());
  TEST_ASSERT_FALSE(sm["configDefaults"].as<bool>());
  TEST_ASSERT_TRUE(sm["configDefaultsReason"].is<const char*>());
  TEST_ASSERT_EQUAL_STRING("", sm["configDefaultsReason"].as<const char*>());
  TEST_ASSERT_TRUE(sm["streakLowered"].is<bool>());
  TEST_ASSERT_FALSE(sm["streakLowered"].as<bool>());
}

// First boot after a defaults boot: normal mode, streak lowered to 3.
void test_health_streak_lowered_reported_outside_safe_mode(void) {
  health_normal();
  gHealth.resetClass = SYSTEM_RESET_CLASS_PLANNED;
  gHealth.record.crashStreak = 3;
  gHealth.streakLowered = true;
  gHealth.stableReached = false;
  build_health(0, 0);
  JsonObject sm = gDoc["health"]["safeMode"];
  TEST_ASSERT_FALSE(sm["active"].as<bool>());
  TEST_ASSERT_FALSE(sm["configDefaults"].as<bool>());
  TEST_ASSERT_EQUAL_STRING("", sm["configDefaultsReason"].as<const char*>());
  TEST_ASSERT_TRUE(sm["streakLowered"].as<bool>());
}

// The reason is printable ASCII made by the system module; this checks that the
// JSON stays valid (and parses back to the same text) with the escaping
// serializer and that nothing of the safe-mode reason leaks into it.
void test_health_defaults_reason_is_valid_json_with_quoted_safe_mode_reason(void) {
  health_defaults_boot(5);
  memset(gHealth.safeModeReason, '"', SYSTEM_HEALTH_REASON_LEN - 1);
  gHealth.safeModeReason[SYSTEM_HEALTH_REASON_LEN - 1] = '\0';
  build_health(0, 0);  // asserts the output parses back
  JsonObject sm = gDoc["health"]["safeMode"];
  TEST_ASSERT_EQUAL(SYSTEM_HEALTH_REASON_LEN - 1, strlen(sm["reason"].as<const char*>()));
  TEST_ASSERT_NULL(strchr(sm["configDefaultsReason"].as<const char*>(), '"'));
  TEST_ASSERT_TRUE(sm["configDefaults"].as<bool>());
}

void test_health_defaults_not_shown_before_init(void) {
  memset(&gHealth, 0, sizeof(gHealth));
  gHealth.configDefaults = true;
  gHealth.streakLowered = true;
  gDoc.clear();
  JsonObject root = gDoc.to<JsonObject>();
  web_status_add_health(root, &gHealth, 0);
  serializeJson(gDoc, gOut, sizeof(gOut));
  TEST_ASSERT_EQUAL_STRING("{\"health\":{\"initialized\":false}}", gOut);
}

void test_health_safe_mode_reason_retry_and_last_crash(void) {
  health_safe_mode();
  mon_ok();
  build_health(60000, 0);  // 1 min into safe mode: 59 min left

  JsonObject h = gDoc["health"];
  TEST_ASSERT_EQUAL_STRING("software", h["resetReason"].as<const char*>());
  TEST_ASSERT_EQUAL_STRING("crash", h["resetClass"].as<const char*>());
  TEST_ASSERT_EQUAL_STRING("health_watchdog", h["restartNote"]["cause"].as<const char*>());
  TEST_ASSERT_EQUAL_STRING("acquisition", h["restartNote"]["detail"].as<const char*>());
  TEST_ASSERT_EQUAL(20, h["bootCount"].as<int>());
  TEST_ASSERT_EQUAL(3, h["crashCount"].as<int>());
  TEST_ASSERT_EQUAL(1, h["brownoutCount"].as<int>());
  TEST_ASSERT_EQUAL(3, h["crashStreak"].as<int>());

  JsonObject sm = h["safeMode"];
  TEST_ASSERT_TRUE(sm["active"].as<bool>());
  TEST_ASSERT_EQUAL_STRING("3 crashes in a row, last: task watchdog (acquisition)",
                           sm["reason"].as<const char*>());
  TEST_ASSERT_EQUAL(59 * 60, sm["retryInS"].as<int>());
  TEST_ASSERT_FALSE(h["stable"].as<bool>());

  JsonObject lc = h["lastCrash"];
  TEST_ASSERT_FALSE(lc.isNull());
  TEST_ASSERT_EQUAL_STRING("software", lc["reason"].as<const char*>());
  TEST_ASSERT_EQUAL_STRING("health_watchdog", lc["cause"].as<const char*>());
  TEST_ASSERT_EQUAL_STRING("acquisition", lc["detail"].as<const char*>());
  TEST_ASSERT_EQUAL_STRING("task watchdog (acquisition)", lc["description"].as<const char*>());
  TEST_ASSERT_EQUAL(95, lc["uptimeS"].as<int>());
  TEST_ASSERT_EQUAL(19, lc["boot"].as<int>());
}

void test_health_last_crash_only_when_crashes_counted(void) {
  health_normal();
  gHealth.record.lastCrash.resetReason = SYSTEM_RESET_PANIC;  // stale data, count 0
  build_health(0, 0);
  TEST_ASSERT_FALSE(gDoc["health"]["lastCrash"].is<JsonObject>());

  gHealth.record.crashCount = 1;
  build_health(0, 0);
  TEST_ASSERT_TRUE(gDoc["health"]["lastCrash"].is<JsonObject>());
  TEST_ASSERT_EQUAL_STRING("panic", gDoc["health"]["lastCrash"]["reason"].as<const char*>());
  TEST_ASSERT_EQUAL_STRING("none", gDoc["health"]["lastCrash"]["cause"].as<const char*>());
  TEST_ASSERT_EQUAL_STRING("", gDoc["health"]["lastCrash"]["detail"].as<const char*>());
  TEST_ASSERT_EQUAL_STRING("panic", gDoc["health"]["lastCrash"]["description"].as<const char*>());
}

void test_health_restart_note_only_when_valid(void) {
  health_normal();
  gHealth.note.valid = false;
  build_health(0, 0);
  TEST_ASSERT_FALSE(gDoc["health"]["restartNote"].is<JsonObject>());

  // A breadcrumb (cause none) is a valid note: it carries the uptime.
  gHealth.note.valid = true;
  gHealth.note.cause = SYSTEM_RESTART_NONE;
  gHealth.note.detail[0] = '\0';
  gHealth.note.uptimeSec = 42;
  build_health(0, 0);
  JsonObject n = gDoc["health"]["restartNote"];
  TEST_ASSERT_EQUAL_STRING("none", n["cause"].as<const char*>());
  TEST_ASSERT_EQUAL_STRING("", n["detail"].as<const char*>());
  TEST_ASSERT_EQUAL(42, n["uptimeS"].as<int>());
}

void test_health_storage_error_only_when_not_ok(void) {
  health_normal();
  gHealth.storageErr = 4357;  // ignored while storageOk
  build_health(0, 0);
  TEST_ASSERT_TRUE(gDoc["health"]["storageOk"].as<bool>());
  TEST_ASSERT_FALSE(gDoc["health"]["storageErr"].is<int>());

  gHealth.storageOk = false;
  gHealth.storageErr = -1;
  gHealth.recordReset = true;
  build_health(0, 0);
  TEST_ASSERT_FALSE(gDoc["health"]["storageOk"].as<bool>());
  TEST_ASSERT_EQUAL(-1, gDoc["health"]["storageErr"].as<int>());
  TEST_ASSERT_TRUE(gDoc["health"]["recordReset"].as<bool>());
}

void test_health_not_initialized_only_flag(void) {
  memset(&gHealth, 0, sizeof(gHealth));
  gHealth.safeMode = true;  // must not show before system_health_boot()
  gDoc.clear();
  JsonObject root = gDoc.to<JsonObject>();
  web_status_add_health(root, &gHealth, 0);
  serializeJson(gDoc, gOut, sizeof(gOut));
  TEST_ASSERT_EQUAL_STRING("{\"health\":{\"initialized\":false}}", gOut);
}

void test_health_out_of_range_enums_are_unknown(void) {
  health_safe_mode();
  gHealth.resetReason = (system_reset_reason_t)200;
  gHealth.resetClass = (system_reset_class_t)200;
  gHealth.note.cause = (system_restart_cause_t)200;
  gHealth.record.lastCrash.resetReason = 200;
  gHealth.record.lastCrash.noteCause = 200;
  build_health(0, 0);
  JsonObject h = gDoc["health"];
  TEST_ASSERT_EQUAL_STRING("unknown", h["resetReason"].as<const char*>());
  TEST_ASSERT_EQUAL_STRING("unknown", h["resetClass"].as<const char*>());
  TEST_ASSERT_EQUAL_STRING("unknown", h["restartNote"]["cause"].as<const char*>());
  TEST_ASSERT_EQUAL_STRING("unknown", h["lastCrash"]["reason"].as<const char*>());
  TEST_ASSERT_EQUAL_STRING("unknown", h["lastCrash"]["cause"].as<const char*>());
}

void test_health_unterminated_and_nonprintable_text_is_safe(void) {
  health_safe_mode();
  memset(gHealth.safeModeReason, 'R', sizeof(gHealth.safeModeReason));  // no NUL
  gHealth.safeModeReason[0] = '\n';
  gHealth.safeModeReason[1] = (char)0xFF;
  memset(gHealth.note.detail, 'D', sizeof(gHealth.note.detail));          // no NUL
  gHealth.note.detail[2] = '\t';
  memset(gHealth.record.lastCrash.detail, 'C', sizeof(gHealth.record.lastCrash.detail));
  build_health(0, 0);
  JsonObject h = gDoc["health"];
  const char* reason = h["safeMode"]["reason"];
  TEST_ASSERT_EQUAL(SYSTEM_HEALTH_REASON_LEN - 1, strlen(reason));
  TEST_ASSERT_EQUAL_STRING_LEN("??RR", reason, 4);
  const char* nd = h["restartNote"]["detail"];
  TEST_ASSERT_EQUAL(SYSTEM_HEALTH_DETAIL_LEN - 1, strlen(nd));
  TEST_ASSERT_EQUAL_STRING_LEN("DD?D", nd, 4);
  TEST_ASSERT_EQUAL(SYSTEM_HEALTH_DETAIL_LEN - 1, strlen(h["lastCrash"]["detail"].as<const char*>()));
}

void test_health_text_is_copied_not_referenced(void) {
  health_safe_mode();
  gDoc.clear();
  JsonObject root = gDoc.to<JsonObject>();
  web_status_add_health(root, &gHealth, 0);
  memset(gHealth.safeModeReason, 'Z', 8);
  memset(gHealth.note.detail, 'Z', 4);
  TEST_ASSERT_EQUAL_STRING("3 crashes in a row, last: task watchdog (acquisition)",
                           gDoc["health"]["safeMode"]["reason"].as<const char*>());
  TEST_ASSERT_EQUAL_STRING("acquisition",
                           gDoc["health"]["restartNote"]["detail"].as<const char*>());
}

void test_safe_mode_retry_in_s_boundaries(void) {
  TEST_ASSERT_EQUAL_UINT32(3600, web_status_safe_mode_retry_in_s(0));
  TEST_ASSERT_EQUAL_UINT32(3600, web_status_safe_mode_retry_in_s(1));   // rounded up
  TEST_ASSERT_EQUAL_UINT32(3599, web_status_safe_mode_retry_in_s(1000));
  TEST_ASSERT_EQUAL_UINT32(1, web_status_safe_mode_retry_in_s(SYSTEM_SAFE_MODE_RETRY_MS - 1));
  TEST_ASSERT_EQUAL_UINT32(0, web_status_safe_mode_retry_in_s(SYSTEM_SAFE_MODE_RETRY_MS));
  TEST_ASSERT_EQUAL_UINT32(0, web_status_safe_mode_retry_in_s(SYSTEM_SAFE_MODE_RETRY_MS + 1));
  TEST_ASSERT_EQUAL_UINT32(0, web_status_safe_mode_retry_in_s(UINT64_MAX));
}

void test_health_retry_in_s_is_zero_when_due(void) {
  health_safe_mode();
  build_health(SYSTEM_SAFE_MODE_RETRY_MS + 5000, 0);  // retry overdue (tick not yet run)
  TEST_ASSERT_EQUAL(0, gDoc["health"]["safeMode"]["retryInS"].as<int>());
  TEST_ASSERT_TRUE(gDoc["health"]["safeMode"]["active"].as<bool>());
}

void test_watchdog_not_ok_and_log_dropped(void) {
  health_normal();
  memset(&gMon, 0, sizeof(gMon));  // monitor not started, TWDT not configured
  build_health(0, 17);
  JsonObject w = gDoc["watchdog"];
  TEST_ASSERT_FALSE(w["running"].as<bool>());
  TEST_ASSERT_FALSE(w["hwWdtOk"].as<bool>());
  TEST_ASSERT_EQUAL(0, w["hwWdtTimeoutS"].as<int>());
  TEST_ASSERT_FALSE(w["idle1Watched"].as<bool>());
  TEST_ASSERT_EQUAL(0, w["watchCount"].as<int>());
  TEST_ASSERT_EQUAL(17, gDoc["logDropped"].as<int>());
}

void test_watchdog_null_status_adds_only_log_dropped(void) {
  gDoc.clear();
  JsonObject root = gDoc.to<JsonObject>();
  web_status_add_watchdog(root, NULL, 3);
  web_status_add_health(root, NULL, 0);
  serializeJson(gDoc, gOut, sizeof(gOut));
  TEST_ASSERT_EQUAL_STRING("{\"logDropped\":3}", gOut);
}

// Worst case of the health members: every string at its buffer length made of
// '"' (escaped to 2 bytes), every number at its widest, every flag at its
// widest value. lastCrash / note names: tried for every reason x cause.
static void fill_health_worst_case(system_reset_reason_t crashReason,
                                   system_restart_cause_t crashCause) {
  memset(&gHealth, 0, sizeof(gHealth));
  gHealth.initialized = true;
  gHealth.resetReason = SYSTEM_RESET_DEEPSLEEP;      // "deep_sleep", the longest
  gHealth.resetClass = SYSTEM_RESET_CLASS_BROWNOUT;  // "brownout"
  gHealth.note.valid = true;
  gHealth.note.cause = SYSTEM_RESTART_USER_NORMAL_BOOT;  // "user_normal_boot"
  gHealth.note.uptimeSec = UINT32_MAX;
  memset(gHealth.note.detail, '"', SYSTEM_HEALTH_DETAIL_LEN - 1);
  gHealth.record.bootCount = UINT32_MAX;
  gHealth.record.crashCount = UINT32_MAX;
  gHealth.record.brownoutCount = UINT32_MAX;
  gHealth.record.crashStreak = 255;
  gHealth.record.lastCrash.uptimeSec = UINT32_MAX;
  gHealth.record.lastCrash.bootCount = UINT32_MAX;
  gHealth.record.lastCrash.resetReason = (uint8_t)crashReason;
  gHealth.record.lastCrash.noteCause = (uint8_t)crashCause;
  memset(gHealth.record.lastCrash.detail, '"', SYSTEM_HEALTH_DETAIL_LEN - 1);
  gHealth.safeMode = true;
  memset(gHealth.safeModeReason, '"', SYSTEM_HEALTH_REASON_LEN - 1);
  gHealth.configDefaults = true;   // adds the reason text (streak 255: widest)
  gHealth.streakLowered = false;   // "false" is one byte wider than "true"
  gHealth.stableReached = false;
  gHealth.storageOk = false;
  gHealth.storageErr = INT32_MIN;
  gHealth.recordReset = false;
  memset(&gMon, 0, sizeof(gMon));
  gMon.hwWdtTimeoutS = UINT32_MAX;
  gMon.watchCount = 255;
  gMon.stackMinFreeBytes = UINT32_MAX;
}

void test_health_max_size_fits_budget(void) {
  size_t worst = 0;
  for (int r = 0; r < SYSTEM_RESET_REASON_COUNT; r++) {
    for (int c = 0; c < SYSTEM_RESTART_CAUSE_COUNT; c++) {
      fill_health_worst_case((system_reset_reason_t)r, (system_restart_cause_t)c);
      size_t len = build_health(0, UINT32_MAX);  // uptime 0: retryInS 3600, the widest
      // members + the comma that joins them to config/boot; not the braces
      size_t members = len - 2 + 1;
      TEST_ASSERT_LESS_OR_EQUAL(WEB_STATUS_HEALTH_JSON_MAX_LEN, members);
      if (members > worst) worst = members;
    }
  }
  char m[48];
  snprintf(m, sizeof(m), "health worst case %u bytes", (unsigned)worst);
  TEST_MESSAGE(m);
  TEST_ASSERT_EQUAL(SYSTEM_HEALTH_REASON_LEN - 1,
                    strlen(gDoc["health"]["safeMode"]["reason"].as<const char*>()));
}

// Everything web_status adds to /api/system at its worst, in one object.
void test_all_members_max_size_fits_budgets(void) {
  fill_worst_case(SYS_ERR_INVALID_PARAM);
  fill_health_worst_case(SYSTEM_RESET_SW, SYSTEM_RESTART_BOOT_OOM);
  web_wifi_status_t wifi;
  memset(&wifi, 0, sizeof(wifi));
  wifi.state = WIFI_CONNECTION_STATE_GOT_IP;
  memset(wifi.ip, 255, sizeof(wifi.ip));
  wifi.rssi = INT8_MIN;
  gDoc.clear();
  JsonObject root = gDoc.to<JsonObject>();
  web_status_add_wifi(root, &wifi);
  web_status_add_config(root, &gCfg);
  web_status_add_boot(root, &gBoot, false);
  web_status_add_health(root, &gHealth, 0);
  web_status_add_watchdog(root, &gMon, UINT32_MAX);
  TEST_ASSERT_FALSE(gDoc.overflowed());
  size_t len = measureJson(gDoc);
  TEST_ASSERT_LESS_OR_EQUAL(WEB_STATUS_WIFI_JSON_MAX_LEN + WEB_STATUS_JSON_MAX_LEN +
                                WEB_STATUS_HEALTH_JSON_MAX_LEN + 2,
                            len);
  TEST_ASSERT_LESS_THAN(sizeof(gOut), len);
  TEST_ASSERT_EQUAL(len, serializeJson(gDoc, gOut, sizeof(gOut)));
  JsonDocument parsed;
  TEST_ASSERT_TRUE(deserializeJson(parsed, (const char*)gOut) == DeserializationError::Ok);
  char m[48];
  snprintf(m, sizeof(m), "all members %u bytes", (unsigned)(len - 2));
  TEST_MESSAGE(m);
}

// ------------------------------------------------------------------ Wi-Fi

static web_wifi_status_t gWifi;

static void wifi_set(connection_state_t state, bool disabled) {
  memset(&gWifi, 0, sizeof(gWifi));
  gWifi.state = state;
  gWifi.stationDisabled = disabled;
  gWifi.ip[0] = 192;
  gWifi.ip[1] = 168;
  gWifi.ip[2] = 1;
  gWifi.ip[3] = 57;
  gWifi.rssi = -61;
}

// Builds only the Wi-Fi members into gOut (and back into gDoc).
static size_t build_wifi(void) {
  gDoc.clear();
  JsonObject root = gDoc.to<JsonObject>();
  web_status_add_wifi(root, &gWifi);
  TEST_ASSERT_FALSE(gDoc.overflowed());
  size_t len = measureJson(gDoc);
  TEST_ASSERT_LESS_THAN(sizeof(gOut), len);
  TEST_ASSERT_EQUAL(len, serializeJson(gDoc, gOut, sizeof(gOut)));
  JsonDocument parsed;
  TEST_ASSERT_TRUE(deserializeJson(parsed, (const char*)gOut) == DeserializationError::Ok);
  gDoc = parsed;
  return len;
}

void test_wifi_got_ip_exact_shape(void) {
  wifi_set(WIFI_CONNECTION_STATE_GOT_IP, false);
  build_wifi();
  TEST_ASSERT_EQUAL_STRING(
      "{\"wifiStatus\":true,\"wifiStateCode\":154,\"wifiStationDisabled\":false,"
      "\"ipAddress\":\"192.168.1.57\",\"rssi\":-61}",
      gOut);
}

void test_wifi_connected_without_ip_is_not_connected(void) {
  wifi_set(WIFI_CONNECTION_STATE_CONNECTED, false);
  build_wifi();
  TEST_ASSERT_EQUAL_STRING(
      "{\"wifiStatus\":false,\"wifiStateCode\":152,\"wifiStationDisabled\":false,"
      "\"ipAddress\":\"Acquiring IP...\",\"rssi\":-61}",
      gOut);
}

// Every state but GOT_IP: wifiStatus false (also IDLE after an AUTH_EXPIRE
// disconnect, where Arduino's WiFi.isConnected() would still say true), no IP
// even if the adapter handed one in, no rssi.
void test_wifi_status_true_only_in_got_ip(void) {
  const connection_state_t notUp[] = {WIFI_CONNECTION_STATE_IDLE,
                                      WIFI_CONNECTION_STATE_CONNECTING,
                                      WIFI_CONNECTION_STATE_RETRY_WAIT};
  for (size_t i = 0; i < sizeof(notUp) / sizeof(notUp[0]); i++) {
    wifi_set(notUp[i], false);
    build_wifi();
    TEST_ASSERT_FALSE(gDoc["wifiStatus"].as<bool>());
    TEST_ASSERT_EQUAL((int)notUp[i], gDoc["wifiStateCode"].as<int>());
    TEST_ASSERT_EQUAL_STRING("0.0.0.0", gDoc["ipAddress"].as<const char*>());
    TEST_ASSERT_FALSE(gDoc["rssi"].is<int>());
  }
  wifi_set(WIFI_CONNECTION_STATE_CONNECTED, false);
  build_wifi();
  TEST_ASSERT_FALSE(gDoc["wifiStatus"].as<bool>());
  wifi_set(WIFI_CONNECTION_STATE_GOT_IP, false);
  build_wifi();
  TEST_ASSERT_TRUE(gDoc["wifiStatus"].as<bool>());
}

void test_wifi_station_disabled_exact_shape(void) {
  wifi_set(WIFI_CONNECTION_STATE_IDLE, true);
  build_wifi();
  TEST_ASSERT_EQUAL_STRING(
      "{\"wifiStatus\":false,\"wifiStateCode\":150,\"wifiStationDisabled\":true,"
      "\"ipAddress\":\"0.0.0.0\"}",
      gOut);
}

void test_wifi_ip_octet_boundaries(void) {
  wifi_set(WIFI_CONNECTION_STATE_GOT_IP, false);
  memset(gWifi.ip, 0, sizeof(gWifi.ip));
  build_wifi();
  TEST_ASSERT_EQUAL_STRING("0.0.0.0", gDoc["ipAddress"].as<const char*>());
  memset(gWifi.ip, 255, sizeof(gWifi.ip));
  gWifi.rssi = -128;
  build_wifi();
  TEST_ASSERT_EQUAL_STRING("255.255.255.255", gDoc["ipAddress"].as<const char*>());
  TEST_ASSERT_EQUAL(-128, gDoc["rssi"].as<int>());
  gWifi.ip[0] = 10;
  gWifi.ip[1] = 0;
  gWifi.ip[2] = 200;
  gWifi.ip[3] = 9;
  gWifi.rssi = 0;
  build_wifi();
  TEST_ASSERT_EQUAL_STRING("10.0.200.9", gDoc["ipAddress"].as<const char*>());
  TEST_ASSERT_EQUAL(0, gDoc["rssi"].as<int>());
}

// A state value outside 150..154 (corrupted memory) is reported as is and
// treated as not connected.
void test_wifi_unknown_state_is_not_connected(void) {
  wifi_set((connection_state_t)999, false);
  build_wifi();
  TEST_ASSERT_FALSE(gDoc["wifiStatus"].as<bool>());
  TEST_ASSERT_EQUAL(999, gDoc["wifiStateCode"].as<int>());
  TEST_ASSERT_EQUAL_STRING("0.0.0.0", gDoc["ipAddress"].as<const char*>());
  TEST_ASSERT_FALSE(gDoc["rssi"].is<int>());
}

void test_wifi_null_adds_nothing(void) {
  gDoc.clear();
  JsonObject root = gDoc.to<JsonObject>();
  web_status_add_wifi(root, NULL);
  web_status_add_wifi(JsonObject(), &gWifi);
  serializeJson(gDoc, gOut, sizeof(gOut));
  TEST_ASSERT_EQUAL_STRING("{}", gOut);
}

// The members keep their place among the other /api/system members (the
// adapter adds them after the flash fields, before mqttStatus).
void test_wifi_members_keep_order_with_others(void) {
  wifi_set(WIFI_CONNECTION_STATE_GOT_IP, false);
  gDoc.clear();
  JsonObject root = gDoc.to<JsonObject>();
  root["flashUsed"] = 1;
  web_status_add_wifi(root, &gWifi);
  root["mqttStatus"] = false;
  serializeJson(gDoc, gOut, sizeof(gOut));
  TEST_ASSERT_EQUAL_STRING(
      "{\"flashUsed\":1,\"wifiStatus\":true,\"wifiStateCode\":154,"
      "\"wifiStationDisabled\":false,\"ipAddress\":\"192.168.1.57\",\"rssi\":-61,"
      "\"mqttStatus\":false}",
      gOut);
}

// Worst case over every state value at its widest, the longest texts and rssi.
void test_wifi_max_size_fits_budget(void) {
  const int states[] = {INT32_MIN, INT32_MAX, WIFI_CONNECTION_STATE_IDLE,
                        WIFI_CONNECTION_STATE_CONNECTING, WIFI_CONNECTION_STATE_CONNECTED,
                        WIFI_CONNECTION_STATE_RETRY_WAIT, WIFI_CONNECTION_STATE_GOT_IP};
  size_t worst = 0;
  for (size_t i = 0; i < sizeof(states) / sizeof(states[0]); i++) {
    for (int disabled = 0; disabled < 2; disabled++) {
      memset(&gWifi, 0, sizeof(gWifi));
      gWifi.state = (connection_state_t)states[i];
      gWifi.stationDisabled = disabled != 0;
      memset(gWifi.ip, 255, sizeof(gWifi.ip));
      gWifi.rssi = INT8_MIN;
      size_t len = build_wifi();
      size_t members = len - 2 + 1;  // no braces, plus the joining comma
      TEST_ASSERT_LESS_OR_EQUAL(WEB_STATUS_WIFI_JSON_MAX_LEN, members);
      if (members > worst) worst = members;
    }
  }
  char m[48];
  snprintf(m, sizeof(m), "wifi worst case %u bytes", (unsigned)worst);
  TEST_MESSAGE(m);
}

// ------------------------------------------------- POST normal-boot decision

void test_normal_boot_gate_reboot_pending_is_503(void) {
  char out[WEB_STATUS_NORMAL_BOOT_JSON_MAX_LEN];
  TEST_ASSERT_EQUAL(503, web_status_normal_boot_gate(true, true, out, sizeof(out)));
  TEST_ASSERT_EQUAL_STRING("{\"status\":\"error\",\"message\":\"Device is rebooting\"}", out);
  TEST_ASSERT_EQUAL(503, web_status_normal_boot_gate(true, false, out, sizeof(out)));
}

void test_normal_boot_gate_not_in_safe_mode_is_409(void) {
  char out[WEB_STATUS_NORMAL_BOOT_JSON_MAX_LEN];
  TEST_ASSERT_EQUAL(409, web_status_normal_boot_gate(false, false, out, sizeof(out)));
  JsonDocument d;
  TEST_ASSERT_TRUE(deserializeJson(d, (const char*)out) == DeserializationError::Ok);
  TEST_ASSERT_EQUAL_STRING("not in safe mode", d["error"].as<const char*>());
  TEST_ASSERT_EQUAL_STRING("error", d["status"].as<const char*>());
  TEST_ASSERT_TRUE(d["message"].is<const char*>());
}

void test_normal_boot_gate_safe_mode_goes_ahead(void) {
  char out[WEB_STATUS_NORMAL_BOOT_JSON_MAX_LEN] = "untouched";
  TEST_ASSERT_EQUAL(0, web_status_normal_boot_gate(false, true, out, sizeof(out)));
  TEST_ASSERT_EQUAL_STRING("untouched", out);
}

void test_normal_boot_reply_scheduled_and_failed(void) {
  char out[WEB_STATUS_NORMAL_BOOT_JSON_MAX_LEN];
  JsonDocument d;
  TEST_ASSERT_EQUAL(202, web_status_normal_boot_reply(true, out, sizeof(out)));
  TEST_ASSERT_TRUE(deserializeJson(d, (const char*)out) == DeserializationError::Ok);
  TEST_ASSERT_EQUAL_STRING("ok", d["status"].as<const char*>());
  TEST_ASSERT_TRUE(d["rebooting"].as<bool>());

  TEST_ASSERT_EQUAL(500, web_status_normal_boot_reply(false, out, sizeof(out)));
  TEST_ASSERT_TRUE(deserializeJson(d, (const char*)out) == DeserializationError::Ok);
  TEST_ASSERT_EQUAL_STRING("error", d["status"].as<const char*>());
  TEST_ASSERT_FALSE(d["rebooting"].as<bool>());
}

void test_normal_boot_bodies_fit_max_len_and_small_buffer_is_empty(void) {
  char out[WEB_STATUS_NORMAL_BOOT_JSON_MAX_LEN];
  (void)web_status_normal_boot_gate(false, false, out, sizeof(out));
  TEST_ASSERT_LESS_THAN(sizeof(out), strlen(out) + 1);
  TEST_ASSERT_TRUE(strlen(out) > 0);
  (void)web_status_normal_boot_reply(true, out, sizeof(out));
  TEST_ASSERT_TRUE(strlen(out) > 0);
  (void)web_status_normal_boot_reply(false, out, sizeof(out));
  TEST_ASSERT_TRUE(strlen(out) > 0);
  (void)web_status_normal_boot_gate(true, false, out, sizeof(out));
  TEST_ASSERT_TRUE(strlen(out) > 0);

  char small[8] = "xxxxxxx";
  TEST_ASSERT_EQUAL(409, web_status_normal_boot_gate(false, false, small, sizeof(small)));
  TEST_ASSERT_EQUAL_STRING("", small);
  TEST_ASSERT_EQUAL(202, web_status_normal_boot_reply(true, small, sizeof(small)));
  TEST_ASSERT_EQUAL_STRING("", small);
  TEST_ASSERT_EQUAL(409, web_status_normal_boot_gate(false, false, NULL, 0));
  TEST_ASSERT_EQUAL(500, web_status_normal_boot_reply(false, NULL, 0));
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
  RUN_TEST(test_boot_safe_mode_and_not_run_total);
  RUN_TEST(test_health_normal_boot_exact_shape);
  RUN_TEST(test_health_safe_mode_reason_retry_and_last_crash);
  RUN_TEST(test_health_defaults_boot_exact_safe_mode_shape);
  RUN_TEST(test_health_defaults_reason_uses_crash_streak);
  RUN_TEST(test_health_defaults_reason_widest_streak_not_truncated);
  RUN_TEST(test_health_defaults_reason_empty_when_not_defaults);
  RUN_TEST(test_health_streak_lowered_reported_outside_safe_mode);
  RUN_TEST(test_health_defaults_reason_is_valid_json_with_quoted_safe_mode_reason);
  RUN_TEST(test_health_defaults_not_shown_before_init);
  RUN_TEST(test_health_last_crash_only_when_crashes_counted);
  RUN_TEST(test_health_restart_note_only_when_valid);
  RUN_TEST(test_health_storage_error_only_when_not_ok);
  RUN_TEST(test_health_not_initialized_only_flag);
  RUN_TEST(test_health_out_of_range_enums_are_unknown);
  RUN_TEST(test_health_unterminated_and_nonprintable_text_is_safe);
  RUN_TEST(test_health_text_is_copied_not_referenced);
  RUN_TEST(test_safe_mode_retry_in_s_boundaries);
  RUN_TEST(test_health_retry_in_s_is_zero_when_due);
  RUN_TEST(test_watchdog_not_ok_and_log_dropped);
  RUN_TEST(test_watchdog_null_status_adds_only_log_dropped);
  RUN_TEST(test_health_max_size_fits_budget);
  RUN_TEST(test_all_members_max_size_fits_budgets);
  RUN_TEST(test_wifi_got_ip_exact_shape);
  RUN_TEST(test_wifi_connected_without_ip_is_not_connected);
  RUN_TEST(test_wifi_status_true_only_in_got_ip);
  RUN_TEST(test_wifi_station_disabled_exact_shape);
  RUN_TEST(test_wifi_ip_octet_boundaries);
  RUN_TEST(test_wifi_unknown_state_is_not_connected);
  RUN_TEST(test_wifi_null_adds_nothing);
  RUN_TEST(test_wifi_members_keep_order_with_others);
  RUN_TEST(test_wifi_max_size_fits_budget);
  RUN_TEST(test_normal_boot_gate_reboot_pending_is_503);
  RUN_TEST(test_normal_boot_gate_not_in_safe_mode_is_409);
  RUN_TEST(test_normal_boot_gate_safe_mode_goes_ahead);
  RUN_TEST(test_normal_boot_reply_scheduled_and_failed);
  RUN_TEST(test_normal_boot_bodies_fit_max_len_and_small_buffer_is_empty);
  return UNITY_END();
}
