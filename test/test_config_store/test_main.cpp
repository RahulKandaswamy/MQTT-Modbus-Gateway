// Host-side tests for atomic, validated config saves and the boot loader with
// backup fallback (ISS-002). The power-cut tests run a save that is cut after
// every possible number of file system operations, then "reboot" and check
// that the loader gets exactly the old or exactly the new configuration.
// Run with:  pio test -e native -f test_config_store

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unity.h>

#include "../fakes/fake_config_fs.h"
#include "config_parse.h"
#include "config_store.h"

/* ----------------------------------------------------------------- inputs */

#define SYSTEM_JSON(ssid, port, scan)                                                       \
  "{\"wifi\":{\"ssid\":\"" ssid "\",\"password\":\"wifi-pass\",\"autoReconnect\":true,"    \
  "\"reconnectTimeoutMs\":20000},"                                                         \
  "\"mqtt\":{\"broker\":\"b.example\",\"port\":" #port ",\"username\":\"u\","              \
  "\"password\":\"p\",\"clientId\":\"c\",\"secure\":false,\"cleanSession\":false,"         \
  "\"autoReconnect\":true,\"keepAlive\":60},"                                              \
  "\"modbus\":{\"baudrate\":19200,\"serialConfig\":\"SERIAL_8E1\",\"txPin\":17,"           \
  "\"rxPin\":18,\"timeoutMs\":1000},"                                                      \
  "\"acquisition\":{\"scanIntervalMs\":" #scan "},"                                        \
  "\"publisher\":{\"publishIntervalMs\":5000},"                                            \
  "\"portal\":{\"username\":\"admin\",\"password\":\"secret\"}}"

static const char* const kSysOlder = SYSTEM_JSON("older-net", 1880, 3000);
static const char* const kSysOld = SYSTEM_JSON("old-net", 1883, 1000);
static const char* const kSysNew = SYSTEM_JSON("new-net", 8883, 2000);

#define TAG(id, topic, type)                                                               \
  "{\"tagId\":" #id ",\"name\":\"N\",\"unit\":\"U\",\"topic\":\"" topic "\","             \
  "\"topicType\":\"PUBLISH\",\"source\":\"MODBUS\",\"access\":\"READ_ONLY\","             \
  "\"dataType\":\"" type "\",\"modbus\":{\"slaveId\":1,\"address\":" #id ","              \
  "\"functionCode\":3,\"wordOrder\":\"WORD_ABCD\"}}"

static const char* const kTagsOlder = "[" TAG(7, "older/a", "TAG_UINT16") "]";
static const char* const kTagsOld = "[" TAG(1, "old/a", "TAG_UINT16") "," TAG(2, "old/b",
                                                                           "TAG_FLOAT32") "]";
static const char* const kTagsNew = "[" TAG(10, "new/a", "TAG_INT16") "," TAG(
    11, "new/b", "TAG_UINT32") "," TAG(12, "new/c", "TAG_BOOL") "]";

/* ------------------------------------------------------------------ state */

static config_status_t st;      // boot load status
static config_status_t result;  // save result
static config_system_t sys;
static config_tag_list_t tags;
static int hookCalls;
static char lastHookMsg[CONFIG_FAULT_MSG_LEN];

static void count_hook(const char* msg) {
  hookCalls++;
  strncpy(lastHookMsg, msg, sizeof(lastHookMsg) - 1);
  lastHookMsg[sizeof(lastHookMsg) - 1] = '\0';
}

void setUp(void) {
  fake_fs_reset();
  config_status_reset(&st);
  config_status_reset(&result);
  memset(&sys, 0, sizeof(sys));
  tags.tags = NULL;
  tags.count = 0;
  hookCalls = 0;
  lastHookMsg[0] = '\0';
  config_set_fault_hook(NULL);
  config_set_parse_memory_limit(0);
  config_store_set_current_unread(false);
}

void tearDown(void) {
  config_tag_list_free(&tags);
  config_set_fault_hook(NULL);
}

/* ---------------------------------------------------------------- helpers */

static bool has_fault(const config_status_t* s, const char* needle) {
  for (uint8_t i = 0; i < s->faultCount; i++) {
    if (strstr(s->faults[i], needle) != NULL) return true;
  }
  return false;
}

static bool has_file_fault(const config_status_t* s, const char* needle) {
  for (uint8_t i = 0; i < s->faultCount; i++) {
    if (strstr(s->faults[i], needle) != NULL && config_fault_is_file_level(s->faults[i])) {
      return true;
    }
  }
  return false;
}

// No reason in a save result may claim an outcome that did not happen.
static void assert_no_outcome_suffix(const config_status_t* s) {
  for (uint8_t i = 0; i < s->faultCount; i++) {
    TEST_ASSERT_NULL_MESSAGE(strstr(s->faults[i], "used"), s->faults[i]);
    TEST_ASSERT_NULL_MESSAGE(strstr(s->faults[i], "skipped"), s->faults[i]);
    TEST_ASSERT_NULL_MESSAGE(strstr(s->faults[i], "0 tags"), s->faults[i]);
  }
}

static void parse_system_expect(const char* text, config_system_t* out) {
  config_status_t tmp;
  config_status_reset(&tmp);
  memset(out, 0, sizeof(*out));
  TEST_ASSERT_EQUAL(SYS_OK, config_parse_system(text, strlen(text), out, &tmp));
  TEST_ASSERT_EQUAL_UINT16_MESSAGE(0, tmp.faultTotal, "test input must be valid");
}

static bool system_equals(const config_system_t* a, const char* text) {
  config_system_t expect;
  parse_system_expect(text, &expect);
  return memcmp(a, &expect, sizeof(expect)) == 0;
}

static bool tags_equal(const config_tag_list_t* a, const char* text) {
  config_status_t tmp;
  config_status_reset(&tmp);
  config_tag_list_t expect = {NULL, 0};
  TEST_ASSERT_EQUAL(SYS_OK, config_parse_tags(text, strlen(text), &expect, &tmp));
  TEST_ASSERT_EQUAL_UINT16_MESSAGE(0, tmp.faultTotal, "test input must be valid");
  bool same = a->count == expect.count;
  for (uint16_t i = 0; same && i < a->count; i++) {
    same = a->tags[i].tagId == expect.tags[i].tagId &&
           a->tags[i].dataType == expect.tags[i].dataType &&
           strcmp(a->tags[i].topic, expect.tags[i].topic) == 0 &&
           a->tags[i].sourceConfig.modbus.address == expect.tags[i].sourceConfig.modbus.address;
  }
  config_tag_list_free(&expect);
  return same;
}

static void boot_system(void) {
  fake_fs_reboot();
  config_status_reset(&st);
  memset(&sys, 0, sizeof(sys));
  config_store_load_system(&kFakeFsOps, &sys, &st);
}

static void boot_tags(void) {
  fake_fs_reboot();
  config_status_reset(&st);
  config_tag_list_free(&tags);
  config_store_load_tags(&kFakeFsOps, &tags, &st);
}

static sys_status_t save_system(const char* text) {
  return config_store_save_system(&kFakeFsOps, text, text != NULL ? strlen(text) : 0, &result);
}

// What the web step does: stream the upload into the .tmp, then commit.
static sys_status_t upload_and_commit_tags(const char* text) {
  if (!fake_fs_write_all(CONFIG_TAGS_TMP_PATH, text, strlen(text))) {
    return SYS_ERR_FAIL;  // upload failed: the web step would discard / not commit
  }
  return config_store_commit_tags(&kFakeFsOps, &result);
}

static void assert_live_system(const char* mainText, const char* bakText) {
  TEST_ASSERT_EQUAL_STRING(mainText, fake_fs_get(CONFIG_SYSTEM_PATH));
  if (bakText == NULL) {
    TEST_ASSERT_FALSE(fake_fs_has(CONFIG_SYSTEM_BAK_PATH));
  } else {
    TEST_ASSERT_EQUAL_STRING(bakText, fake_fs_get(CONFIG_SYSTEM_BAK_PATH));
  }
  TEST_ASSERT_FALSE(fake_fs_has(CONFIG_SYSTEM_TMP_PATH));
}

static void assert_live_tags(const char* mainText, const char* bakText) {
  TEST_ASSERT_EQUAL_STRING(mainText, fake_fs_get(CONFIG_TAGS_PATH));
  if (bakText == NULL) {
    TEST_ASSERT_FALSE(fake_fs_has(CONFIG_TAGS_BAK_PATH));
  } else {
    TEST_ASSERT_EQUAL_STRING(bakText, fake_fs_get(CONFIG_TAGS_BAK_PATH));
  }
  TEST_ASSERT_FALSE(fake_fs_has(CONFIG_TAGS_TMP_PATH));
}

/* FS operations of a successful save over a usable file:
 * write .tmp, read .tmp, read main, remove .bak, rename main->.bak,
 * rename .tmp->main. */
#define SYSTEM_SAVE_OPS 6
/* Tag upload (write .tmp, done by the web step) + commit (5 operations). */
#define TAGS_UPLOAD_AND_COMMIT_OPS 6

/* ====================================================== system: save path */

void test_save_system_valid_moves_old_to_backup(void) {
  fake_fs_put(CONFIG_SYSTEM_PATH, kSysOld);
  TEST_ASSERT_EQUAL(SYS_OK, save_system(kSysNew));
  TEST_ASSERT_EQUAL_UINT16(0, result.faultTotal);
  assert_live_system(kSysNew, kSysOld);
  TEST_ASSERT_EQUAL_INT_MESSAGE(SYSTEM_SAVE_OPS, gFakeFs.opCount, gFakeFs.log);
}

void test_save_system_replaces_older_backup(void) {
  fake_fs_put(CONFIG_SYSTEM_PATH, kSysOld);
  fake_fs_put(CONFIG_SYSTEM_BAK_PATH, kSysOlder);
  TEST_ASSERT_EQUAL(SYS_OK, save_system(kSysNew));
  assert_live_system(kSysNew, kSysOld);
  TEST_ASSERT_EQUAL_INT_MESSAGE(SYSTEM_SAVE_OPS, gFakeFs.opCount, gFakeFs.log);
}

void test_save_system_without_existing_file(void) {
  TEST_ASSERT_EQUAL(SYS_OK, save_system(kSysNew));
  assert_live_system(kSysNew, NULL);
  boot_system();
  TEST_ASSERT_TRUE(system_equals(&sys, kSysNew));
}

void test_save_system_works_when_rename_overwrites(void) {
  gFakeFs.renameOverwrites = true;
  fake_fs_put(CONFIG_SYSTEM_PATH, kSysOld);
  fake_fs_put(CONFIG_SYSTEM_BAK_PATH, kSysOlder);
  TEST_ASSERT_EQUAL(SYS_OK, save_system(kSysNew));
  assert_live_system(kSysNew, kSysOld);
}

void test_save_system_does_not_call_fault_hook(void) {
  config_set_fault_hook(count_hook);
  fake_fs_put(CONFIG_SYSTEM_PATH, kSysOld);
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, save_system("{}"));
  TEST_ASSERT_EQUAL(SYS_OK, save_system(kSysNew));
  TEST_ASSERT_EQUAL_INT(0, hookCalls);
  TEST_ASSERT_TRUE(config_get_fault_hook() == count_hook);  // restored
}

/* ------------------------------------------------------ system: rejection */

static void assert_system_rejected(const char* text, const char* reason) {
  fake_fs_put(CONFIG_SYSTEM_PATH, kSysOld);
  fake_fs_put(CONFIG_SYSTEM_BAK_PATH, kSysOlder);
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, save_system(text));
  assert_live_system(kSysOld, kSysOlder);
  TEST_ASSERT_TRUE_MESSAGE(has_fault(&result, reason), reason);
  TEST_ASSERT_TRUE(result.faultTotal > 0);
  assert_no_outcome_suffix(&result);
}

void test_save_system_rejects_invalid_json(void) {
  assert_system_rejected("{\"wifi\":", "system_config.json: bad JSON");
}

void test_save_system_rejects_non_object_root(void) {
  assert_system_rejected("[1,2]", "root not an object");
}

void test_save_system_rejects_empty_object_with_missing_sections(void) {
  assert_system_rejected("{}", "missing section wifi");
  const char* names[] = {"wifi", "mqtt", "modbus", "acquisition", "publisher", "portal"};
  for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
    char needle[40];
    snprintf(needle, sizeof(needle), "missing section %s", names[i]);
    TEST_ASSERT_TRUE_MESSAGE(has_fault(&result, needle), needle);
  }
  TEST_ASSERT_EQUAL_UINT16(6, result.faultTotal);
}

void test_save_system_rejects_one_missing_section(void) {
  // kSysNew without the "portal" section.
  char text[1024];
  strncpy(text, kSysNew, sizeof(text) - 1);
  text[sizeof(text) - 1] = '\0';
  char* portal = strstr(text, ",\"portal\"");
  TEST_ASSERT_NOT_NULL(portal);
  strcpy(portal, "}");
  assert_system_rejected(text, "missing section portal");
  TEST_ASSERT_EQUAL_UINT16(1, result.faultTotal);
}

void test_save_system_rejects_wrong_type_field(void) {
  char text[1024];
  strncpy(text, kSysNew, sizeof(text) - 1);
  text[sizeof(text) - 1] = '\0';
  char* port = strstr(text, "\"port\":8883");
  TEST_ASSERT_NOT_NULL(port);
  memcpy(port, "\"port\":\"xy\"", 11);  // same length as "port":8883
  assert_system_rejected(text, "mqtt.port wrong type");
}

void test_save_system_rejects_out_of_range_field(void) {
  char text[1024];
  strncpy(text, kSysNew, sizeof(text) - 1);
  text[sizeof(text) - 1] = '\0';
  char* port = strstr(text, "\"port\":8883");
  TEST_ASSERT_NOT_NULL(port);
  memcpy(port, "\"port\":0   ", 11);
  assert_system_rejected(text, "mqtt.port out of range");
}

void test_save_system_rejects_empty(void) {
  assert_system_rejected("", "missing or empty");
  TEST_ASSERT_EQUAL_INT(0, gFakeFs.opCount);  // nothing touched
}

void test_save_system_rejects_null_text(void) {
  assert_system_rejected(NULL, "missing or empty");
}

void test_save_system_rejects_oversized(void) {
  static char big[CONFIG_SYSTEM_MAX_BYTES + 2];
  memset(big, ' ', sizeof(big) - 1);
  big[0] = '{';
  big[sizeof(big) - 2] = '}';
  big[sizeof(big) - 1] = '\0';
  TEST_ASSERT_EQUAL_size_t(CONFIG_SYSTEM_MAX_BYTES + 1, strlen(big));
  assert_system_rejected(big, "larger than 16384 bytes");
  TEST_ASSERT_EQUAL_INT(0, gFakeFs.opCount);
}

void test_save_system_accepts_exact_size_limit(void) {
  static char exact[CONFIG_SYSTEM_MAX_BYTES + 1];
  size_t n = strlen(kSysNew);
  memcpy(exact, kSysNew, n);
  memset(exact + n, ' ', CONFIG_SYSTEM_MAX_BYTES - n);
  exact[CONFIG_SYSTEM_MAX_BYTES] = '\0';
  TEST_ASSERT_EQUAL(SYS_OK, save_system(exact));
  boot_system();
  TEST_ASSERT_TRUE(system_equals(&sys, kSysNew));
}

void test_save_system_reject_removes_stale_tmp(void) {
  fake_fs_put(CONFIG_SYSTEM_TMP_PATH, "garbage");
  assert_system_rejected("{\"wifi\":", "bad JSON");
}

/* ---------------------------------------------- system: storage failures */

void test_save_system_silent_short_write_fails_and_keeps_old(void) {
  fake_fs_put(CONFIG_SYSTEM_PATH, kSysOld);
  gFakeFs.silentTornWriteOp = 0;
  TEST_ASSERT_EQUAL(SYS_ERR_FAIL, save_system(kSysNew));
  TEST_ASSERT_TRUE(has_file_fault(&result, "temp file differs"));
  assert_live_system(kSysOld, NULL);
}

void test_save_system_write_failure_keeps_old(void) {
  fake_fs_put(CONFIG_SYSTEM_PATH, kSysOld);
  gFakeFs.failOp = 0;
  TEST_ASSERT_EQUAL(SYS_ERR_FAIL, save_system(kSysNew));
  TEST_ASSERT_TRUE(has_file_fault(&result, "system_config.json: save failed, cannot write"));
  assert_live_system(kSysOld, NULL);
}

void test_save_system_final_rename_failure_restores_old(void) {
  fake_fs_put(CONFIG_SYSTEM_PATH, kSysOld);
  fake_fs_put(CONFIG_SYSTEM_BAK_PATH, kSysOlder);
  gFakeFs.failOp = SYSTEM_SAVE_OPS - 1;  // rename .tmp -> main
  TEST_ASSERT_EQUAL(SYS_ERR_FAIL, save_system(kSysNew));
  TEST_ASSERT_TRUE(has_file_fault(&result, "cannot rename temp file"));
  // The old file was moved back from .bak; .tmp removed.
  TEST_ASSERT_EQUAL_STRING(kSysOld, fake_fs_get(CONFIG_SYSTEM_PATH));
  TEST_ASSERT_FALSE(fake_fs_has(CONFIG_SYSTEM_TMP_PATH));
  boot_system();
  TEST_ASSERT_TRUE(system_equals(&sys, kSysOld));
  TEST_ASSERT_FALSE(st.systemFromBackup);
}

void test_save_system_every_single_op_failure_leaves_old(void) {
  for (int k = 0; k < SYSTEM_SAVE_OPS; k++) {
    setUp();
    fake_fs_put(CONFIG_SYSTEM_PATH, kSysOld);
    fake_fs_put(CONFIG_SYSTEM_BAK_PATH, kSysOlder);
    gFakeFs.failOp = k;
    char msg[48];
    snprintf(msg, sizeof(msg), "failing op %d", k);
    TEST_ASSERT_EQUAL_MESSAGE(SYS_ERR_FAIL, save_system(kSysNew), msg);
    TEST_ASSERT_FALSE_MESSAGE(fake_fs_has(CONFIG_SYSTEM_TMP_PATH), msg);
    boot_system();
    TEST_ASSERT_TRUE_MESSAGE(system_equals(&sys, kSysOld), msg);
    TEST_ASSERT_EQUAL_MESSAGE(CONFIG_SOURCE_FILE, st.systemSource, msg);
  }
}

/* --------------------------------------------------- system: power cuts */

// Saves NEW over OLD (optionally with an OLDER .bak), cuts the power after
// `ops` operations, reboots and returns true if NEW was loaded. Asserts the
// load is exactly OLD or NEW and the status says where it came from.
static bool system_power_cut_run(int ops, bool withOlderBak) {
  setUp();
  fake_fs_put(CONFIG_SYSTEM_PATH, kSysOld);
  if (withOlderBak) fake_fs_put(CONFIG_SYSTEM_BAK_PATH, kSysOlder);
  gFakeFs.crashAfter = ops;
  sys_status_t rc = save_system(kSysNew);

  char msg[64];
  snprintf(msg, sizeof(msg), "cut after %d ops, older bak %d", ops, (int)withOlderBak);
  TEST_ASSERT_EQUAL_MESSAGE(ops >= SYSTEM_SAVE_OPS ? SYS_OK : SYS_ERR_FAIL, rc, msg);

  boot_system();
  TEST_ASSERT_FALSE_MESSAGE(fake_fs_has(CONFIG_SYSTEM_TMP_PATH), msg);
  TEST_ASSERT_EQUAL_MESSAGE(CONFIG_SOURCE_FILE, st.systemSource, msg);
  bool isNew = system_equals(&sys, kSysNew);
  bool isOld = system_equals(&sys, kSysOld);
  TEST_ASSERT_TRUE_MESSAGE(isNew || isOld, msg);
  if (isNew) {
    TEST_ASSERT_FALSE_MESSAGE(st.systemFromBackup, msg);
    TEST_ASSERT_EQUAL_UINT16_MESSAGE(0, st.faultTotal, msg);
  } else if (st.systemFromBackup) {
    TEST_ASSERT_EQUAL_UINT16_MESSAGE(1, st.faultTotal, msg);
    TEST_ASSERT_TRUE_MESSAGE(has_file_fault(&st, "system_config.json: missing or empty, backup used"),
                             msg);
  } else {
    TEST_ASSERT_EQUAL_UINT16_MESSAGE(0, st.faultTotal, msg);
  }
  return isNew;
}

void test_system_power_cut_at_every_step_loads_old_or_new(void) {
  for (int withBak = 0; withBak <= 1; withBak++) {
    for (int n = 0; n <= SYSTEM_SAVE_OPS; n++) {
      bool isNew = system_power_cut_run(n, withBak != 0);
      char msg[48];
      snprintf(msg, sizeof(msg), "cut after %d ops", n);
      // The new file takes effect exactly with the last operation.
      TEST_ASSERT_EQUAL_MESSAGE(n >= SYSTEM_SAVE_OPS, isNew, msg);
    }
  }
}

void test_system_power_cut_during_tmp_write_loads_old(void) {
  fake_fs_put(CONFIG_SYSTEM_PATH, kSysOld);
  gFakeFs.tornWriteOp = 0;  // half of .tmp written, then the power fails
  TEST_ASSERT_EQUAL(SYS_ERR_FAIL, save_system(kSysNew));
  TEST_ASSERT_TRUE(fake_fs_has(CONFIG_SYSTEM_TMP_PATH));  // torn file left behind
  boot_system();
  TEST_ASSERT_TRUE(system_equals(&sys, kSysOld));
  TEST_ASSERT_FALSE(st.systemFromBackup);
  TEST_ASSERT_EQUAL_UINT16(0, st.faultTotal);
  TEST_ASSERT_FALSE(fake_fs_has(CONFIG_SYSTEM_TMP_PATH));
}

// Device booted from .bak because main was corrupt; the next save must not
// replace that good .bak with the corrupt file.
void test_system_save_over_corrupt_main_keeps_good_backup(void) {
  fake_fs_put(CONFIG_SYSTEM_PATH, "{\"wifi\":{");
  fake_fs_put(CONFIG_SYSTEM_BAK_PATH, kSysOld);
  TEST_ASSERT_EQUAL(SYS_OK, save_system(kSysNew));
  assert_live_system(kSysNew, kSysOld);
}

void test_system_power_cut_with_corrupt_main_loads_backup_or_new(void) {
  // Ops: write, read tmp, read main, exists main, remove main, rename = 6.
  for (int n = 0; n <= 6; n++) {
    setUp();
    fake_fs_put(CONFIG_SYSTEM_PATH, "{\"wifi\":{");
    fake_fs_put(CONFIG_SYSTEM_BAK_PATH, kSysOld);
    gFakeFs.crashAfter = n;
    (void)save_system(kSysNew);
    boot_system();
    char msg[48];
    snprintf(msg, sizeof(msg), "cut after %d ops", n);
    bool isNew = system_equals(&sys, kSysNew);
    TEST_ASSERT_TRUE_MESSAGE(isNew || system_equals(&sys, kSysOld), msg);
    TEST_ASSERT_EQUAL_MESSAGE(n >= 6, isNew, msg);
    TEST_ASSERT_EQUAL_MESSAGE(!isNew, st.systemFromBackup, msg);
  }
}

/* ============================================================ system: boot */

void test_boot_system_main_valid(void) {
  fake_fs_put(CONFIG_SYSTEM_PATH, kSysOld);
  fake_fs_put(CONFIG_SYSTEM_BAK_PATH, kSysOlder);
  boot_system();
  TEST_ASSERT_TRUE(system_equals(&sys, kSysOld));
  TEST_ASSERT_FALSE(st.systemFromBackup);
  TEST_ASSERT_EQUAL_UINT16(0, st.faultTotal);
}

void test_boot_system_corrupt_main_uses_backup(void) {
  config_set_fault_hook(count_hook);
  fake_fs_put(CONFIG_SYSTEM_PATH, "{\"wifi\":{");
  fake_fs_put(CONFIG_SYSTEM_BAK_PATH, kSysOld);
  boot_system();
  TEST_ASSERT_TRUE(system_equals(&sys, kSysOld));
  TEST_ASSERT_EQUAL(CONFIG_SOURCE_FILE, st.systemSource);
  TEST_ASSERT_TRUE(st.systemFromBackup);
  TEST_ASSERT_EQUAL_UINT16(1, st.faultTotal);
  TEST_ASSERT_TRUE(has_file_fault(&st, "system_config.json: bad JSON"));
  TEST_ASSERT_TRUE(has_fault(&st, ", backup used"));
  TEST_ASSERT_FALSE(has_fault(&st, "defaults used"));
  TEST_ASSERT_TRUE(config_has_faults(&st));
  // Logged once, with the final message (no "defaults used" from the main parse).
  TEST_ASSERT_EQUAL_INT(1, hookCalls);
  TEST_ASSERT_NOT_NULL(strstr(lastHookMsg, "backup used"));
}

void test_boot_system_missing_main_uses_backup(void) {
  fake_fs_put(CONFIG_SYSTEM_BAK_PATH, kSysOld);
  boot_system();
  TEST_ASSERT_TRUE(system_equals(&sys, kSysOld));
  TEST_ASSERT_TRUE(st.systemFromBackup);
  TEST_ASSERT_TRUE(has_file_fault(&st, "system_config.json: missing or empty, backup used"));
}

void test_boot_system_oversized_main_uses_backup(void) {
  static char big[CONFIG_SYSTEM_MAX_BYTES + 2];
  memset(big, ' ', sizeof(big) - 1);
  big[sizeof(big) - 1] = '\0';
  fake_fs_put(CONFIG_SYSTEM_PATH, big);
  fake_fs_put(CONFIG_SYSTEM_BAK_PATH, kSysOld);
  boot_system();
  TEST_ASSERT_TRUE(system_equals(&sys, kSysOld));
  TEST_ASSERT_TRUE(has_file_fault(&st, "larger than 16384 bytes, backup used"));
}

void test_boot_system_field_fault_in_main_does_not_use_backup(void) {
  char text[1024];
  strncpy(text, kSysNew, sizeof(text) - 1);
  text[sizeof(text) - 1] = '\0';
  char* port = strstr(text, "\"port\":8883");
  TEST_ASSERT_NOT_NULL(port);
  memcpy(port, "\"port\":\"xy\"", 11);
  fake_fs_put(CONFIG_SYSTEM_PATH, text);
  fake_fs_put(CONFIG_SYSTEM_BAK_PATH, kSysOld);
  boot_system();
  TEST_ASSERT_FALSE(st.systemFromBackup);
  TEST_ASSERT_EQUAL_STRING("new-net", sys.wifi.ssid);
  TEST_ASSERT_EQUAL_UINT16(1883, sys.mqtt.port);  // field default
  TEST_ASSERT_EQUAL_UINT16(1, st.faultTotal);
  TEST_ASSERT_TRUE(has_fault(&st, "mqtt.port wrong type, default used"));
}

void test_boot_system_main_without_sections_is_tolerated(void) {
  fake_fs_put(CONFIG_SYSTEM_PATH, "{}");
  fake_fs_put(CONFIG_SYSTEM_BAK_PATH, kSysOld);
  boot_system();
  TEST_ASSERT_FALSE(st.systemFromBackup);
  TEST_ASSERT_EQUAL(CONFIG_SOURCE_FILE, st.systemSource);
  TEST_ASSERT_EQUAL_STRING("abcd", sys.wifi.ssid);  // defaults per field, as before
}

void test_boot_system_corrupt_main_no_backup_uses_defaults(void) {
  fake_fs_put(CONFIG_SYSTEM_PATH, "{\"wifi\":{");
  boot_system();
  config_system_t defaults;
  config_system_defaults(&defaults);
  TEST_ASSERT_EQUAL_MEMORY(&defaults, &sys, sizeof(defaults));
  TEST_ASSERT_EQUAL(CONFIG_SOURCE_DEFAULTS, st.systemSource);
  TEST_ASSERT_FALSE(st.systemFromBackup);
  TEST_ASSERT_EQUAL_UINT16(1, st.faultTotal);
  TEST_ASSERT_TRUE(has_file_fault(&st, "system_config.json: bad JSON"));
  TEST_ASSERT_TRUE(has_fault(&st, "defaults used"));
}

void test_boot_system_nothing_uses_defaults_like_before(void) {
  boot_system();
  TEST_ASSERT_EQUAL(CONFIG_SOURCE_DEFAULTS, st.systemSource);
  TEST_ASSERT_EQUAL_UINT16(1, st.faultTotal);
  TEST_ASSERT_EQUAL_STRING("system_config.json: missing or empty, defaults used", st.faults[0]);
}

void test_boot_system_corrupt_main_and_backup_uses_defaults(void) {
  fake_fs_put(CONFIG_SYSTEM_PATH, "{\"wifi\":{");
  fake_fs_put(CONFIG_SYSTEM_BAK_PATH, "not json");
  boot_system();
  TEST_ASSERT_EQUAL(CONFIG_SOURCE_DEFAULTS, st.systemSource);
  TEST_ASSERT_FALSE(st.systemFromBackup);
  TEST_ASSERT_EQUAL_UINT16(2, st.faultTotal);
  TEST_ASSERT_TRUE(has_file_fault(&st, "bad JSON"));
  TEST_ASSERT_TRUE(has_file_fault(&st, "system_config.json: backup unusable too"));
  TEST_ASSERT_EQUAL_STRING("abcd", sys.wifi.ssid);
}

void test_boot_system_leftover_tmp_removed_and_ignored(void) {
  fake_fs_put(CONFIG_SYSTEM_PATH, kSysOld);
  fake_fs_put(CONFIG_SYSTEM_TMP_PATH, kSysNew);  // complete but never swapped in
  boot_system();
  TEST_ASSERT_TRUE(system_equals(&sys, kSysOld));
  TEST_ASSERT_FALSE(fake_fs_has(CONFIG_SYSTEM_TMP_PATH));
  TEST_ASSERT_EQUAL_UINT16(0, st.faultTotal);
}

void test_boot_system_null_ops_uses_defaults(void) {
  config_store_load_system(NULL, &sys, &st);
  TEST_ASSERT_EQUAL(CONFIG_SOURCE_DEFAULTS, st.systemSource);
  TEST_ASSERT_TRUE(has_file_fault(&st, "system_config.json: no filesystem access"));
}

void test_boot_system_backup_faults_follow_file_level_fault(void) {
  // .bak has one field fault: it is used, with the field fault reported.
  char text[1024];
  strncpy(text, kSysOld, sizeof(text) - 1);
  text[sizeof(text) - 1] = '\0';
  char* port = strstr(text, "\"port\":1883");
  TEST_ASSERT_NOT_NULL(port);
  memcpy(port, "\"port\":\"xy\"", 11);
  fake_fs_put(CONFIG_SYSTEM_BAK_PATH, text);
  fake_fs_put(CONFIG_SYSTEM_PATH, "");
  boot_system();
  TEST_ASSERT_TRUE(st.systemFromBackup);
  TEST_ASSERT_EQUAL_STRING("old-net", sys.wifi.ssid);
  TEST_ASSERT_EQUAL_UINT16(2, st.faultTotal);
  TEST_ASSERT_TRUE(config_fault_is_file_level(st.faults[0]));
  TEST_ASSERT_TRUE(has_fault(&st, "mqtt.port wrong type"));
}

/* ======================================================== tags: save path */

void test_commit_tags_valid_moves_old_to_backup(void) {
  fake_fs_put(CONFIG_TAGS_PATH, kTagsOld);
  TEST_ASSERT_EQUAL(SYS_OK, upload_and_commit_tags(kTagsNew));
  TEST_ASSERT_EQUAL_UINT16(0, result.faultTotal);
  assert_live_tags(kTagsNew, kTagsOld);
  TEST_ASSERT_EQUAL_INT_MESSAGE(TAGS_UPLOAD_AND_COMMIT_OPS, gFakeFs.opCount, gFakeFs.log);
}

void test_commit_tags_empty_array_is_valid(void) {
  fake_fs_put(CONFIG_TAGS_PATH, kTagsOld);
  TEST_ASSERT_EQUAL(SYS_OK, upload_and_commit_tags("[]"));
  assert_live_tags("[]", kTagsOld);
  boot_tags();
  TEST_ASSERT_EQUAL_UINT16(0, tags.count);
  TEST_ASSERT_EQUAL(CONFIG_SOURCE_FILE, st.tagsSource);
  TEST_ASSERT_EQUAL_UINT16(0, st.faultTotal);
}

static void assert_tags_rejected(const char* upload, const char* reason) {
  fake_fs_put(CONFIG_TAGS_PATH, kTagsOld);
  fake_fs_put(CONFIG_TAGS_BAK_PATH, kTagsOlder);
  if (upload != NULL) fake_fs_put(CONFIG_TAGS_TMP_PATH, upload);
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, config_store_commit_tags(&kFakeFsOps, &result));
  assert_live_tags(kTagsOld, kTagsOlder);
  TEST_ASSERT_TRUE_MESSAGE(has_fault(&result, reason), reason);
  assert_no_outcome_suffix(&result);
}

void test_commit_tags_rejects_one_skipped_tag(void) {
  assert_tags_rejected("[" TAG(1, "a", "TAG_UINT16") "," TAG(1, "b", "TAG_UINT16") "]",
                       "tag 1: duplicate tagId");
  TEST_ASSERT_EQUAL_UINT16(1, result.faultTotal);
  TEST_ASSERT_EQUAL_UINT16(1, result.tagsSkipped);
}

void test_commit_tags_rejects_defaulted_enum(void) {
  assert_tags_rejected("[{\"tagId\":1,\"topic\":\"t\",\"dataType\":\"TAG_UINT16\","
                       "\"access\":\"SOMETIMES\",\"modbus\":{}}]",
                       "tag 1: unknown access");
}

void test_commit_tags_rejects_invalid_json(void) {
  assert_tags_rejected("[{\"tagId\":", "tag_config.json: bad JSON");
}

void test_commit_tags_rejects_object_root(void) {
  assert_tags_rejected("{}", "tag_config.json: root not an array");
}

void test_commit_tags_rejects_empty_upload(void) {
  assert_tags_rejected("", "tag_config.json: missing or empty");
}

void test_commit_tags_rejects_missing_upload(void) {
  assert_tags_rejected(NULL, "tag_config.json: missing or empty");
}

void test_commit_tags_rejects_oversized_upload(void) {
  size_t n = CONFIG_TAGS_MAX_BYTES + 1;
  char* big = (char*)malloc(n + 1);
  TEST_ASSERT_NOT_NULL(big);
  memset(big, ' ', n);
  big[0] = '[';
  big[n - 1] = ']';
  big[n] = '\0';
  assert_tags_rejected(big, "tag_config.json: larger than 262144 bytes");
  free(big);
}

void test_commit_tags_unreadable_upload_fails(void) {
  fake_fs_put(CONFIG_TAGS_PATH, kTagsOld);
  fake_fs_put(CONFIG_TAGS_TMP_PATH, kTagsNew);
  gFakeFs.failOp = 0;  // read .tmp
  TEST_ASSERT_EQUAL(SYS_ERR_FAIL, config_store_commit_tags(&kFakeFsOps, &result));
  TEST_ASSERT_TRUE(has_file_fault(&result, "tag_config.json: save failed, temp file not readable"));
  assert_live_tags(kTagsOld, NULL);
}

void test_discard_tags_removes_tmp(void) {
  fake_fs_put(CONFIG_TAGS_PATH, kTagsOld);
  fake_fs_put(CONFIG_TAGS_TMP_PATH, "[{\"half");
  config_store_discard_tags(&kFakeFsOps);
  assert_live_tags(kTagsOld, NULL);
  config_store_discard_tags(&kFakeFsOps);  // nothing to remove: fine
}

void test_commit_tags_null_result_rejected(void) {
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, config_store_commit_tags(&kFakeFsOps, NULL));
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM,
                    config_store_save_system(&kFakeFsOps, kSysNew, strlen(kSysNew), NULL));
}

/* ----------------------------------------------------- tags: power cuts */

void test_tags_power_cut_at_every_step_loads_old_or_new(void) {
  for (int withBak = 0; withBak <= 1; withBak++) {
    for (int n = 0; n <= TAGS_UPLOAD_AND_COMMIT_OPS; n++) {
      setUp();
      fake_fs_put(CONFIG_TAGS_PATH, kTagsOld);
      if (withBak) fake_fs_put(CONFIG_TAGS_BAK_PATH, kTagsOlder);
      gFakeFs.crashAfter = n;
      sys_status_t rc = upload_and_commit_tags(kTagsNew);

      char msg[48];
      snprintf(msg, sizeof(msg), "cut after %d ops, older bak %d", n, withBak);
      TEST_ASSERT_EQUAL_MESSAGE(n >= TAGS_UPLOAD_AND_COMMIT_OPS ? SYS_OK : SYS_ERR_FAIL, rc, msg);

      boot_tags();
      TEST_ASSERT_FALSE_MESSAGE(fake_fs_has(CONFIG_TAGS_TMP_PATH), msg);
      TEST_ASSERT_EQUAL_MESSAGE(CONFIG_SOURCE_FILE, st.tagsSource, msg);
      bool isNew = tags_equal(&tags, kTagsNew);
      bool isOld = tags_equal(&tags, kTagsOld);
      TEST_ASSERT_TRUE_MESSAGE(isNew || isOld, msg);
      TEST_ASSERT_EQUAL_MESSAGE(n >= TAGS_UPLOAD_AND_COMMIT_OPS, isNew, msg);
      TEST_ASSERT_EQUAL_UINT16_MESSAGE(tags.count, st.tagsLoaded, msg);
      TEST_ASSERT_EQUAL_UINT16_MESSAGE(0, st.tagsSkipped, msg);
      if (st.tagsFromBackup) {
        TEST_ASSERT_TRUE_MESSAGE(isOld, msg);
        TEST_ASSERT_TRUE_MESSAGE(
            has_file_fault(&st, "tag_config.json: missing or empty, backup used"), msg);
      } else {
        TEST_ASSERT_EQUAL_UINT16_MESSAGE(0, st.faultTotal, msg);
      }
    }
  }
}

void test_tags_power_cut_during_upload_loads_old(void) {
  fake_fs_put(CONFIG_TAGS_PATH, kTagsOld);
  gFakeFs.tornWriteOp = 0;
  TEST_ASSERT_EQUAL(SYS_ERR_FAIL, upload_and_commit_tags(kTagsNew));
  TEST_ASSERT_TRUE(fake_fs_has(CONFIG_TAGS_TMP_PATH));
  boot_tags();
  TEST_ASSERT_TRUE(tags_equal(&tags, kTagsOld));
  TEST_ASSERT_FALSE(st.tagsFromBackup);
  TEST_ASSERT_FALSE(fake_fs_has(CONFIG_TAGS_TMP_PATH));
}

void test_tags_silent_short_upload_rejected(void) {
  fake_fs_put(CONFIG_TAGS_PATH, kTagsOld);
  gFakeFs.silentTornWriteOp = 0;  // upload truncated without an error
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, upload_and_commit_tags(kTagsNew));
  TEST_ASSERT_TRUE(has_file_fault(&result, "tag_config.json: bad JSON"));
  assert_live_tags(kTagsOld, NULL);
}

/* ============================================================== tags: boot */

void test_boot_tags_corrupt_main_uses_backup(void) {
  fake_fs_put(CONFIG_TAGS_PATH, "[{\"tagId\":1,");
  fake_fs_put(CONFIG_TAGS_BAK_PATH, kTagsOld);
  boot_tags();
  TEST_ASSERT_TRUE(tags_equal(&tags, kTagsOld));
  TEST_ASSERT_EQUAL(CONFIG_SOURCE_FILE, st.tagsSource);
  TEST_ASSERT_TRUE(st.tagsFromBackup);
  TEST_ASSERT_EQUAL_UINT16(2, st.tagsLoaded);
  TEST_ASSERT_EQUAL_UINT16(1, st.faultTotal);
  TEST_ASSERT_TRUE(has_file_fault(&st, "tag_config.json: bad JSON"));
  TEST_ASSERT_TRUE(has_fault(&st, ", backup used"));
}

void test_boot_tags_skipped_tag_in_main_does_not_use_backup(void) {
  fake_fs_put(CONFIG_TAGS_PATH, "[" TAG(1, "a", "TAG_UINT16") ",{\"tagId\":2}]");
  fake_fs_put(CONFIG_TAGS_BAK_PATH, kTagsOld);
  boot_tags();
  TEST_ASSERT_FALSE(st.tagsFromBackup);
  TEST_ASSERT_EQUAL_UINT16(1, tags.count);
  TEST_ASSERT_EQUAL_UINT16(1, st.tagsLoaded);
  TEST_ASSERT_EQUAL_UINT16(1, st.tagsSkipped);
  TEST_ASSERT_TRUE(has_fault(&st, "tag 2: missing dataType, skipped"));
}

void test_boot_tags_corrupt_main_no_backup_zero_tags(void) {
  fake_fs_put(CONFIG_TAGS_PATH, "[{\"tagId\":1,");
  boot_tags();
  TEST_ASSERT_EQUAL_UINT16(0, tags.count);
  TEST_ASSERT_NULL(tags.tags);
  TEST_ASSERT_EQUAL(CONFIG_SOURCE_DEFAULTS, st.tagsSource);
  TEST_ASSERT_FALSE(st.tagsFromBackup);
  TEST_ASSERT_EQUAL_UINT16(1, st.faultTotal);
  TEST_ASSERT_TRUE(has_fault(&st, "tag_config.json: bad JSON"));
  TEST_ASSERT_TRUE(has_fault(&st, ", 0 tags"));
}

void test_boot_tags_corrupt_main_and_backup_zero_tags(void) {
  fake_fs_put(CONFIG_TAGS_PATH, "[{\"tagId\":1,");
  fake_fs_put(CONFIG_TAGS_BAK_PATH, "{}");
  boot_tags();
  TEST_ASSERT_EQUAL_UINT16(0, tags.count);
  TEST_ASSERT_EQUAL(CONFIG_SOURCE_DEFAULTS, st.tagsSource);
  TEST_ASSERT_TRUE(has_file_fault(&st, "tag_config.json: backup unusable too"));
}

void test_boot_tags_leftover_tmp_removed_and_ignored(void) {
  fake_fs_put(CONFIG_TAGS_PATH, kTagsOld);
  fake_fs_put(CONFIG_TAGS_TMP_PATH, kTagsNew);
  boot_tags();
  TEST_ASSERT_TRUE(tags_equal(&tags, kTagsOld));
  TEST_ASSERT_FALSE(fake_fs_has(CONFIG_TAGS_TMP_PATH));
  TEST_ASSERT_EQUAL_UINT16(0, st.faultTotal);
}

void test_boot_tags_save_over_corrupt_main_keeps_good_backup(void) {
  fake_fs_put(CONFIG_TAGS_PATH, "[{\"tagId\":1,");
  fake_fs_put(CONFIG_TAGS_BAK_PATH, kTagsOld);
  TEST_ASSERT_EQUAL(SYS_OK, upload_and_commit_tags(kTagsNew));
  assert_live_tags(kTagsNew, kTagsOld);
}

/* ------------------------------------------------ memory during a save */

static const char* rep(char c, int n) {
  static char bufs[8][160];
  static int next = 0;
  char* b = bufs[next++ % 8];
  memset(b, c, (size_t)n);
  b[n] = '\0';
  return b;
}

// A valid system file whose strings are all near their maximum length (all
// different, so ArduinoJson cannot share them): parsing it needs clearly more
// memory than the short NEW / OLDER files.
static const char* sys_old_big(void) {
  static char buf[2048];
  snprintf(buf, sizeof(buf),
           "{\"wifi\":{\"ssid\":\"%s\",\"password\":\"%s\",\"autoReconnect\":true,"
           "\"reconnectTimeoutMs\":20000},"
           "\"mqtt\":{\"broker\":\"%s\",\"port\":1883,\"username\":\"%s\","
           "\"password\":\"%s\",\"clientId\":\"%s\",\"secure\":false,"
           "\"cleanSession\":false,\"autoReconnect\":true,\"keepAlive\":60},"
           "\"modbus\":{\"baudrate\":19200,\"serialConfig\":\"SERIAL_8E1\",\"txPin\":17,"
           "\"rxPin\":18,\"timeoutMs\":1000},"
           "\"acquisition\":{\"scanIntervalMs\":1000},\"publisher\":{\"publishIntervalMs\":5000},"
           "\"portal\":{\"username\":\"%s\",\"password\":\"%s\"}}",
           rep('a', 32), rep('b', 64), rep('c', 120), rep('d', 64), rep('e', 128), rep('f', 64),
           rep('g', 32), rep('h', 64));
  return buf;
}

// Tag file with `n` valid tags (n <= 40).
static const char* tags_with(int n) {
  static char buf[40 * 320];
  size_t used = 0;
  buf[used++] = '[';
  for (int i = 0; i < n; i++) {
    used += (size_t)snprintf(buf + used, sizeof(buf) - used,
                             "%s{\"tagId\":%d,\"name\":\"name%d\",\"unit\":\"unit%d\","
                             "\"topic\":\"big/topic/%d\",\"dataType\":\"TAG_UINT16\","
                             "\"modbus\":{\"slaveId\":1,\"address\":%d}}",
                             i ? "," : "", 100 + i, i, i, i, i);
  }
  snprintf(buf + used, sizeof(buf) - used, "]");
  return buf;
}

// Parses with a memory cap; true if no memory failure occurred.
static bool parse_fits(bool isTags, const char* text, size_t limit) {
  config_status_t s;
  config_status_reset(&s);
  config_set_parse_memory_limit(limit);
  if (isTags) {
    config_tag_list_t l = {NULL, 0};
    (void)config_parse_tags(text, strlen(text), &l, &s);
    config_tag_list_free(&l);
  } else {
    config_system_t out;
    (void)config_parse_system_for_save(text, strlen(text), &out, &s);
  }
  config_set_parse_memory_limit(0);
  return !s.noMemory;
}

// Smallest parse memory limit (16-byte steps) at which `text` parses.
static size_t min_limit(bool isTags, const char* text) {
  for (size_t limit = 16; limit < 256u * 1024u; limit += 16) {
    if (parse_fits(isTags, text, limit)) return limit;
  }
  TEST_FAIL_MESSAGE("no limit fits");
  return 0;
}

// A cap at which NEW and OLDER parse but the big OLD file does not.
static size_t small_limit(bool isTags) {
  size_t a = min_limit(isTags, isTags ? kTagsNew : kSysNew);
  size_t b = min_limit(isTags, isTags ? kTagsOlder : kSysOlder);
  size_t limit = a > b ? a : b;
  TEST_ASSERT_FALSE_MESSAGE(parse_fits(isTags, isTags ? tags_with(30) : sys_old_big(), limit),
                            "big OLD file must need more memory");
  return limit;
}

// Regression (review of 5ffc3a5): running out of memory while checking the
// current file must not count as "current file corrupt" (which deleted it
// and kept the OLDER .bak).
void test_save_system_no_memory_for_current_file_keeps_it(void) {
  size_t limit = small_limit(false);
  char old[2048];
  strcpy(old, sys_old_big());
  fake_fs_put(CONFIG_SYSTEM_PATH, old);
  fake_fs_put(CONFIG_SYSTEM_BAK_PATH, kSysOlder);
  config_set_parse_memory_limit(limit);
  sys_status_t rc = save_system(kSysNew);
  config_set_parse_memory_limit(0);
  TEST_ASSERT_EQUAL(SYS_ERR_NO_MEMORY, rc);
  assert_live_system(old, kSysOlder);
  TEST_ASSERT_TRUE(result.noMemory);
  TEST_ASSERT_TRUE(has_file_fault(&result, "system_config.json: save failed, not enough memory"));
}

void test_commit_tags_no_memory_for_current_file_keeps_it(void) {
  size_t limit = small_limit(true);
  static char old[40 * 320];
  strcpy(old, tags_with(30));
  fake_fs_put(CONFIG_TAGS_PATH, old);
  fake_fs_put(CONFIG_TAGS_BAK_PATH, kTagsOlder);
  config_set_parse_memory_limit(limit);
  sys_status_t rc = upload_and_commit_tags(kTagsNew);
  config_set_parse_memory_limit(0);
  TEST_ASSERT_EQUAL(SYS_ERR_NO_MEMORY, rc);
  assert_live_tags(old, kTagsOlder);
  TEST_ASSERT_TRUE(has_file_fault(&result, "tag_config.json: save failed, not enough memory"));
}

// Same situation, power cut after every operation of the (aborted) save:
// write .tmp, read .tmp, read main, remove .tmp.
void test_system_no_memory_power_cut_matrix_loads_old(void) {
  size_t limit = small_limit(false);
  char old[2048];
  strcpy(old, sys_old_big());
  for (int n = 0; n <= 4; n++) {
    setUp();
    fake_fs_put(CONFIG_SYSTEM_PATH, old);
    fake_fs_put(CONFIG_SYSTEM_BAK_PATH, kSysOlder);
    gFakeFs.crashAfter = n;
    config_set_parse_memory_limit(limit);
    (void)save_system(kSysNew);
    config_set_parse_memory_limit(0);
    boot_system();
    char msg[48];
    snprintf(msg, sizeof(msg), "cut after %d ops", n);
    TEST_ASSERT_TRUE_MESSAGE(system_equals(&sys, old), msg);
    TEST_ASSERT_FALSE_MESSAGE(st.systemFromBackup, msg);
    TEST_ASSERT_EQUAL_STRING_MESSAGE(kSysOlder, fake_fs_get(CONFIG_SYSTEM_BAK_PATH), msg);
  }
}

// Boot may fall back to .bak when main does not fit in memory, but a later
// save must still not delete main because of it.
void test_boot_main_no_memory_uses_backup_and_save_keeps_main(void) {
  size_t limit = small_limit(false);
  char old[2048];
  strcpy(old, sys_old_big());
  fake_fs_put(CONFIG_SYSTEM_PATH, old);
  fake_fs_put(CONFIG_SYSTEM_BAK_PATH, kSysOlder);

  config_set_parse_memory_limit(limit);
  boot_system();
  TEST_ASSERT_TRUE(system_equals(&sys, kSysOlder));
  TEST_ASSERT_TRUE(st.systemFromBackup);
  TEST_ASSERT_TRUE(st.noMemory);
  TEST_ASSERT_TRUE(has_file_fault(&st, "not enough memory to parse, backup used"));

  config_set_parse_memory_limit(limit);
  TEST_ASSERT_EQUAL(SYS_ERR_NO_MEMORY, save_system(kSysNew));
  config_set_parse_memory_limit(0);
  assert_live_system(old, kSysOlder);

  boot_system();  // enough memory again
  TEST_ASSERT_TRUE(system_equals(&sys, old));
  TEST_ASSERT_FALSE(st.systemFromBackup);
  TEST_ASSERT_FALSE(st.noMemory);
}

void test_save_system_no_memory_validating_new_file(void) {
  fake_fs_put(CONFIG_SYSTEM_PATH, kSysOld);
  config_set_parse_memory_limit(64);
  sys_status_t rc = save_system(kSysNew);
  config_set_parse_memory_limit(0);
  TEST_ASSERT_EQUAL(SYS_ERR_NO_MEMORY, rc);  // not "your file is invalid"
  TEST_ASSERT_TRUE(result.noMemory);
  TEST_ASSERT_TRUE(has_file_fault(&result, "system_config.json: not enough memory to parse"));
  assert_no_outcome_suffix(&result);
  assert_live_system(kSysOld, NULL);
}

void test_commit_tags_no_memory_validating_new_file(void) {
  fake_fs_put(CONFIG_TAGS_PATH, kTagsOld);
  config_set_parse_memory_limit(64);
  sys_status_t rc = upload_and_commit_tags(kTagsNew);
  config_set_parse_memory_limit(0);
  TEST_ASSERT_EQUAL(SYS_ERR_NO_MEMORY, rc);
  TEST_ASSERT_TRUE(has_file_fault(&result, "tag_config.json: not enough memory to parse"));
  assert_no_outcome_suffix(&result);
  assert_live_tags(kTagsOld, NULL);
}

void test_save_system_no_memory_reading_tmp(void) {
  fake_fs_put(CONFIG_SYSTEM_PATH, kSysOld);
  gFakeFs.noMemoryReadOp = 1;  // read .tmp
  TEST_ASSERT_EQUAL(SYS_ERR_NO_MEMORY, save_system(kSysNew));
  TEST_ASSERT_TRUE(has_file_fault(&result, "system_config.json: save failed, not enough memory"));
  assert_live_system(kSysOld, NULL);
}

void test_save_system_no_memory_reading_main(void) {
  fake_fs_put(CONFIG_SYSTEM_PATH, kSysOld);
  fake_fs_put(CONFIG_SYSTEM_BAK_PATH, kSysOlder);
  gFakeFs.noMemoryReadOp = 2;  // read main
  TEST_ASSERT_EQUAL(SYS_ERR_NO_MEMORY, save_system(kSysNew));
  assert_live_system(kSysOld, kSysOlder);
}

void test_boot_main_read_no_memory_uses_backup(void) {
  fake_fs_put(CONFIG_SYSTEM_PATH, kSysOld);
  fake_fs_put(CONFIG_SYSTEM_BAK_PATH, kSysOlder);
  fake_fs_reboot();
  gFakeFs.noMemoryReadOp = 1;  // op 0 exists .tmp, op 1 read main
  config_status_reset(&st);
  config_store_load_system(&kFakeFsOps, &sys, &st);
  TEST_ASSERT_TRUE(system_equals(&sys, kSysOlder));
  TEST_ASSERT_TRUE(st.systemFromBackup);
  TEST_ASSERT_TRUE(st.noMemory);
  TEST_ASSERT_TRUE(has_file_fault(&st, "not enough memory to read, backup used"));
}

/* -------------------------- content that ArduinoJson reports as NoMemory */

// A tag file with a 65536-char name: ArduinoJson returns NoMemory although
// no allocation fails. It is unparseable content, not a memory shortage.
static char* tags_with_overlong_name(void) {
  const char* head = "[{\"tagId\":1,\"topic\":\"t\",\"name\":\"";
  const char* tail = "\",\"dataType\":\"TAG_UINT16\",\"modbus\":{}}]";
  size_t h = strlen(head), t = strlen(tail), n = 65536;
  char* buf = (char*)malloc(h + n + t + 1);
  TEST_ASSERT_NOT_NULL(buf);
  memcpy(buf, head, h);
  memset(buf + h, 'x', n);
  memcpy(buf + h + n, tail, t + 1);
  return buf;
}

void test_commit_tags_replaces_main_with_overlong_string(void) {
  char* bad = tags_with_overlong_name();
  fake_fs_put(CONFIG_TAGS_PATH, bad);
  free(bad);
  fake_fs_put(CONFIG_TAGS_BAK_PATH, kTagsOld);
  TEST_ASSERT_EQUAL(SYS_OK, upload_and_commit_tags(kTagsNew));  // not SYS_ERR_NO_MEMORY
  assert_live_tags(kTagsNew, kTagsOld);  // unusable main dropped, good .bak kept
  TEST_ASSERT_FALSE(result.noMemory);
}

void test_commit_tags_rejects_upload_with_overlong_string(void) {
  char* bad = tags_with_overlong_name();
  assert_tags_rejected(bad, "tag_config.json: string or document too big");
  free(bad);
  TEST_ASSERT_FALSE(result.noMemory);
}

void test_boot_tags_overlong_main_uses_backup_without_memory_flag(void) {
  char* bad = tags_with_overlong_name();
  fake_fs_put(CONFIG_TAGS_PATH, bad);
  free(bad);
  fake_fs_put(CONFIG_TAGS_BAK_PATH, kTagsOld);
  boot_tags();
  TEST_ASSERT_TRUE(tags_equal(&tags, kTagsOld));
  TEST_ASSERT_TRUE(st.tagsFromBackup);
  TEST_ASSERT_FALSE(st.noMemory);
  TEST_ASSERT_TRUE(has_file_fault(&st, "string or document too big, backup used"));
}

/* ------------------------------------------- save-only required fields */

static const char* sys_new_with(const char* from, const char* to) {
  static char buf[1024];
  const char* at = strstr(kSysNew, from);
  TEST_ASSERT_NOT_NULL_MESSAGE(at, from);
  size_t head = (size_t)(at - kSysNew);
  snprintf(buf, sizeof(buf), "%.*s%s%s", (int)head, kSysNew, to, at + strlen(from));
  return buf;
}

// bootFault: the fault boot records for the same file (NULL = none).
static void assert_required_rejected_boot(const char* from, const char* to, const char* reason,
                                          const char* bootFault) {
  char text[1024];
  strcpy(text, sys_new_with(from, to));
  assert_system_rejected(text, reason);
  TEST_ASSERT_EQUAL_UINT16_MESSAGE(1, result.faultTotal, reason);
  // Boot stays tolerant: the same file loads (its own content is used).
  config_status_t s;
  config_status_reset(&s);
  config_system_t out;
  TEST_ASSERT_EQUAL(SYS_OK, config_parse_system(text, strlen(text), &out, &s));
  TEST_ASSERT_EQUAL_MESSAGE(CONFIG_SOURCE_FILE, s.systemSource, reason);
  if (bootFault == NULL) {
    TEST_ASSERT_EQUAL_UINT16_MESSAGE(0, s.faultTotal, reason);
  } else {
    TEST_ASSERT_EQUAL_UINT16_MESSAGE(1, s.faultTotal, reason);
    TEST_ASSERT_EQUAL_STRING_MESSAGE(bootFault, s.faults[0], reason);
  }
}

static void assert_required_rejected(const char* from, const char* to, const char* reason) {
  assert_required_rejected_boot(from, to, reason, NULL);
}

void test_save_system_rejects_missing_wifi_ssid(void) {
  assert_required_rejected("\"ssid\":\"new-net\",", "", "system: missing wifi.ssid");
}
// Boot keeps "" (station off, hotspot only) and reports it (ISS-044).
void test_save_system_rejects_empty_wifi_ssid(void) {
  assert_required_rejected_boot("\"ssid\":\"new-net\"", "\"ssid\":\"\"", "system: wifi.ssid empty",
                                "system: wifi.ssid empty: Wi-Fi station off, hotspot only");
}

/* ------------------------------------------------- Wi-Fi fields (ISS-044) */

static const char kWifiPassFault[] =
    "system: wifi.password must be empty (open) or 8-64 characters";

// A stored file with an empty SSID (hand-edited, uploadfs) boots from the main
// file with the station off: "" kept, one fault, config.ok false. The backup
// is not used for a field fault.
void test_boot_system_empty_wifi_ssid_kept_with_fault(void) {
  fake_fs_put(CONFIG_SYSTEM_PATH, sys_new_with("\"ssid\":\"new-net\"", "\"ssid\":\"\""));
  fake_fs_put(CONFIG_SYSTEM_BAK_PATH, kSysOld);
  boot_system();
  TEST_ASSERT_FALSE(st.systemFromBackup);
  TEST_ASSERT_EQUAL(CONFIG_SOURCE_FILE, st.systemSource);
  TEST_ASSERT_EQUAL_STRING("", sys.wifi.ssid);
  TEST_ASSERT_EQUAL_UINT16(8883, sys.mqtt.port);  // rest of the main file used
  TEST_ASSERT_EQUAL_UINT16(1, st.faultTotal);
  TEST_ASSERT_EQUAL_STRING("system: wifi.ssid empty: Wi-Fi station off, hotspot only",
                           st.faults[0]);
  TEST_ASSERT_TRUE(config_has_faults(&st));
}

void test_boot_system_short_wifi_password_kept_with_fault(void) {
  fake_fs_put(CONFIG_SYSTEM_PATH,
              sys_new_with("\"password\":\"wifi-pass\"", "\"password\":\"1234567\""));
  fake_fs_put(CONFIG_SYSTEM_BAK_PATH, kSysOld);
  boot_system();
  TEST_ASSERT_FALSE(st.systemFromBackup);
  TEST_ASSERT_EQUAL_STRING("new-net", sys.wifi.ssid);
  TEST_ASSERT_EQUAL_STRING("1234567", sys.wifi.password);
  TEST_ASSERT_EQUAL_UINT16(1, st.faultTotal);
  TEST_ASSERT_EQUAL_STRING(kWifiPassFault, st.faults[0]);
  TEST_ASSERT_TRUE(config_has_faults(&st));
}

// The valid fixture (8+ character password, 20 s retry) boots unchanged.
void test_boot_system_valid_wifi_unchanged_without_faults(void) {
  fake_fs_put(CONFIG_SYSTEM_PATH, kSysNew);
  boot_system();
  TEST_ASSERT_TRUE(system_equals(&sys, kSysNew));
  TEST_ASSERT_EQUAL_STRING("new-net", sys.wifi.ssid);
  TEST_ASSERT_EQUAL_STRING("wifi-pass", sys.wifi.password);
  TEST_ASSERT_EQUAL_UINT32(20000, sys.wifi.reconnectTimeoutMs);
  TEST_ASSERT_EQUAL_UINT16(0, st.faultTotal);
  TEST_ASSERT_FALSE(config_has_faults(&st));
}

void test_save_system_accepts_open_network(void) {
  char text[1024];
  strcpy(text, sys_new_with("\"password\":\"wifi-pass\"", "\"password\":\"\""));
  fake_fs_put(CONFIG_SYSTEM_PATH, kSysOld);
  TEST_ASSERT_EQUAL(SYS_OK, save_system(text));
  TEST_ASSERT_EQUAL_UINT16(0, result.faultTotal);
  assert_live_system(text, kSysOld);
}

void test_save_system_accepts_64_char_hex_psk(void) {
  char to[96];
  snprintf(to, sizeof(to), "\"password\":\"%s\"", rep('f', 64));
  char text[1024];
  strcpy(text, sys_new_with("\"password\":\"wifi-pass\"", to));
  fake_fs_put(CONFIG_SYSTEM_PATH, kSysOld);
  TEST_ASSERT_EQUAL(SYS_OK, save_system(text));
  assert_live_system(text, kSysOld);
}
void test_save_system_rejects_missing_mqtt_broker(void) {
  assert_required_rejected("\"broker\":\"b.example\",", "", "system: missing mqtt.broker");
}
void test_save_system_rejects_empty_mqtt_broker(void) {
  assert_required_rejected("\"broker\":\"b.example\"", "\"broker\":\"\"",
                           "system: mqtt.broker empty");
}
void test_save_system_rejects_missing_mqtt_port(void) {
  assert_required_rejected("\"port\":8883,", "", "system: missing mqtt.port");
}
void test_save_system_rejects_missing_portal_username(void) {
  assert_required_rejected("\"username\":\"admin\",", "", "system: missing portal.username");
}
// Boot does not keep empty portal credentials (ISS-030): defaults + a fault.
void test_save_system_rejects_empty_portal_username(void) {
  assert_required_rejected_boot("\"username\":\"admin\"", "\"username\":\"\"",
                                "system: portal.username empty",
                                "system: portal.username empty, defaults used");
}
void test_save_system_rejects_missing_portal_password(void) {
  assert_required_rejected(",\"password\":\"secret\"", "", "system: missing portal.password");
}
void test_save_system_rejects_empty_portal_password(void) {
  assert_required_rejected_boot("\"password\":\"secret\"", "\"password\":\"\"",
                                "system: portal.password empty",
                                "system: portal.password empty, defaults used");
}

// ISS-030: a stored file with an empty portal password (old file, uploadfs)
// still boots from the main file, with admin/admin and a field fault; the
// backup is not used for a field fault.
void test_boot_system_empty_portal_password_uses_default_credentials(void) {
  fake_fs_put(CONFIG_SYSTEM_PATH, sys_new_with("\"password\":\"secret\"", "\"password\":\"\""));
  fake_fs_put(CONFIG_SYSTEM_BAK_PATH, kSysOld);
  boot_system();
  TEST_ASSERT_FALSE(st.systemFromBackup);
  TEST_ASSERT_EQUAL(CONFIG_SOURCE_FILE, st.systemSource);
  TEST_ASSERT_EQUAL_STRING("new-net", sys.wifi.ssid);
  TEST_ASSERT_EQUAL_STRING("admin", sys.portalUsername);
  TEST_ASSERT_EQUAL_STRING("admin", sys.portalPassword);
  TEST_ASSERT_EQUAL_UINT16(1, st.faultTotal);
  TEST_ASSERT_EQUAL_STRING("system: portal.password empty, defaults used", st.faults[0]);
  TEST_ASSERT_TRUE(config_has_faults(&st));
}

// Main unusable, backup has an empty portal password: the backup is used,
// its credentials are reset and its field fault is reported after the
// "backup used" file fault.
void test_boot_system_backup_with_empty_portal_password_uses_default_credentials(void) {
  fake_fs_put(CONFIG_SYSTEM_PATH, "{\"wifi\":{");
  fake_fs_put(CONFIG_SYSTEM_BAK_PATH,
              sys_new_with("\"password\":\"secret\"", "\"password\":\"\""));
  boot_system();
  TEST_ASSERT_TRUE(st.systemFromBackup);
  TEST_ASSERT_EQUAL(CONFIG_SOURCE_FILE, st.systemSource);
  TEST_ASSERT_EQUAL_STRING("new-net", sys.wifi.ssid);  // backup content used
  TEST_ASSERT_EQUAL_STRING("admin", sys.portalUsername);
  TEST_ASSERT_EQUAL_STRING("admin", sys.portalPassword);
  TEST_ASSERT_EQUAL_UINT16(2, st.faultTotal);
  TEST_ASSERT_EQUAL_STRING("system_config.json: bad JSON (IncompleteInput), backup used",
                           st.faults[0]);
  TEST_ASSERT_EQUAL_STRING("system: portal.password empty, defaults used", st.faults[1]);
}

// Both portal fields empty in the stored file: one credentials fault.
void test_boot_system_both_portal_fields_empty_one_fault(void) {
  fake_fs_put(CONFIG_SYSTEM_PATH,
              sys_new_with("\"portal\":{\"username\":\"admin\",\"password\":\"secret\"}",
                           "\"portal\":{\"username\":\"\",\"password\":\"\"}"));
  boot_system();
  TEST_ASSERT_FALSE(st.systemFromBackup);
  TEST_ASSERT_EQUAL(CONFIG_SOURCE_FILE, st.systemSource);
  TEST_ASSERT_EQUAL_STRING("admin", sys.portalUsername);
  TEST_ASSERT_EQUAL_STRING("admin", sys.portalPassword);
  TEST_ASSERT_EQUAL_UINT16(1, st.faultTotal);
  TEST_ASSERT_EQUAL_STRING("system: portal credentials empty, defaults used", st.faults[0]);
}

/* --------------------------------- exact rejection text, one per format */

// The save result of a rejection must state the problem only: no outcome
// ending ("default used", "defaults used", "skipped", "0 tags") because
// nothing was used or skipped - nothing was saved.
static bool result_has_exact(const char* text) {
  for (uint8_t i = 0; i < result.faultCount; i++) {
    if (strcmp(result.faults[i], text) == 0) return true;
  }
  return false;
}

static void assert_system_rejected_exact(const char* from, const char* to, const char* exact) {
  char text[1024];
  strcpy(text, sys_new_with(from, to));
  fake_fs_put(CONFIG_SYSTEM_PATH, kSysOld);
  TEST_ASSERT_EQUAL_MESSAGE(SYS_ERR_INVALID_PARAM, save_system(text), exact);
  TEST_ASSERT_EQUAL_UINT16_MESSAGE(1, result.faultTotal, exact);
  TEST_ASSERT_EQUAL_STRING(exact, result.faults[0]);
  assert_live_system(kSysOld, NULL);
}

void test_reject_text_system_wrong_type(void) {
  assert_system_rejected_exact("\"port\":8883", "\"port\":true", "system: mqtt.port wrong type");
}
void test_reject_text_system_wrong_type_string(void) {
  assert_system_rejected_exact("\"clientId\":\"c\"", "\"clientId\":5",
                               "system: mqtt.clientId wrong type");
}
void test_reject_text_system_wrong_type_bool(void) {
  assert_system_rejected_exact("\"secure\":false", "\"secure\":1",
                               "system: mqtt.secure wrong type");
}
void test_reject_text_system_out_of_range(void) {
  assert_system_rejected_exact("\"port\":8883", "\"port\":70000",
                               "system: mqtt.port out of range");
}
void test_reject_text_system_out_of_range_negative(void) {
  assert_system_rejected_exact("\"timeoutMs\":1000", "\"timeoutMs\":-5",
                               "system: modbus.timeoutMs out of range");
}
void test_reject_text_system_too_long(void) {
  char longSsid[64];
  snprintf(longSsid, sizeof(longSsid), "\"ssid\":\"%s\"", rep('s', CONFIG_WIFI_SSID_LEN));
  assert_system_rejected_exact("\"ssid\":\"new-net\"", longSsid, "system: wifi.ssid too long");
}
void test_reject_text_system_unknown_value(void) {
  assert_system_rejected_exact("\"serialConfig\":\"SERIAL_8E1\"", "\"serialConfig\":\"SERIAL_9X9\"",
                               "system: modbus.serialConfig unknown value");
}
// ISS-044: same text as the boot fault (it states no outcome to strip).
void test_reject_text_system_wifi_password_one_char(void) {
  assert_system_rejected_exact("\"password\":\"wifi-pass\"", "\"password\":\"x\"", kWifiPassFault);
}
void test_reject_text_system_wifi_password_seven_chars(void) {
  assert_system_rejected_exact("\"password\":\"wifi-pass\"", "\"password\":\"1234567\"",
                               kWifiPassFault);
}
void test_reject_text_system_wifi_password_too_long(void) {
  char to[96];
  snprintf(to, sizeof(to), "\"password\":\"%s\"", rep('f', 65));
  assert_system_rejected_exact("\"password\":\"wifi-pass\"", to, "system: wifi.password too long");
}
void test_reject_text_system_wifi_reconnect_below_1000(void) {
  assert_system_rejected_exact("\"reconnectTimeoutMs\":20000", "\"reconnectTimeoutMs\":999",
                               "system: wifi.reconnectTimeoutMs out of range");
}
void test_reject_text_system_not_an_object(void) {
  assert_system_rejected_exact("\"publisher\":{\"publishIntervalMs\":5000}", "\"publisher\":7",
                               "system: publisher not an object");
}
void test_reject_text_system_bad_json(void) {
  fake_fs_put(CONFIG_SYSTEM_PATH, kSysOld);
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, save_system("{\"wifi\":"));
  TEST_ASSERT_EQUAL_STRING("system_config.json: bad JSON (IncompleteInput)", result.faults[0]);
}
void test_reject_text_system_root_not_object(void) {
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, save_system("[]"));
  TEST_ASSERT_EQUAL_STRING("system_config.json: root not an object", result.faults[0]);
}
void test_reject_text_system_empty_and_too_large(void) {
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, save_system(""));
  TEST_ASSERT_EQUAL_STRING("system_config.json: missing or empty", result.faults[0]);
  static char big[CONFIG_SYSTEM_MAX_BYTES + 2];
  memset(big, ' ', sizeof(big) - 1);
  big[sizeof(big) - 1] = '\0';
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, save_system(big));
  TEST_ASSERT_EQUAL_STRING("system_config.json: larger than 16384 bytes", result.faults[0]);
}
void test_reject_text_system_memory(void) {
  config_set_parse_memory_limit(64);
  sys_status_t rc = save_system(kSysNew);
  config_set_parse_memory_limit(0);
  TEST_ASSERT_EQUAL(SYS_ERR_NO_MEMORY, rc);
  TEST_ASSERT_TRUE(result_has_exact("system_config.json: not enough memory to parse"));
  assert_no_outcome_suffix(&result);
}

static void assert_tags_rejected_exact(const char* upload, const char* exact) {
  fake_fs_put(CONFIG_TAGS_PATH, kTagsOld);
  fake_fs_put(CONFIG_TAGS_TMP_PATH, upload);
  TEST_ASSERT_EQUAL_MESSAGE(SYS_ERR_INVALID_PARAM,
                            config_store_commit_tags(&kFakeFsOps, &result), exact);
  TEST_ASSERT_TRUE_MESSAGE(result_has_exact(exact), result.faultCount ? result.faults[0] : exact);
  assert_no_outcome_suffix(&result);
  assert_live_tags(kTagsOld, NULL);
}

void test_reject_text_tag_skipped_with_id(void) {
  assert_tags_rejected_exact("[{\"tagId\":4,\"topic\":\"t\"}]", "tag 4: missing dataType");
}
void test_reject_text_tag_skipped_without_id(void) {
  assert_tags_rejected_exact("[{\"topic\":\"t\"}]", "tag[0]: missing tagId");
}
void test_reject_text_tag_unknown_source(void) {
  assert_tags_rejected_exact(
      "[{\"tagId\":1,\"topic\":\"t\",\"dataType\":\"TAG_UINT16\",\"source\":\"X\","
      "\"modbus\":{}}]",
      "tag 1: unknown source");
}
void test_reject_text_tag_unknown_topic_type(void) {
  assert_tags_rejected_exact(
      "[{\"tagId\":1,\"topic\":\"t\",\"dataType\":\"TAG_UINT16\",\"topicType\":\"X\","
      "\"modbus\":{}}]",
      "tag 1: unknown topicType");
}
void test_reject_text_tag_unknown_access(void) {
  assert_tags_rejected_exact(
      "[{\"tagId\":1,\"topic\":\"t\",\"dataType\":\"TAG_UINT16\",\"access\":\"X\","
      "\"modbus\":{}}]",
      "tag 1: unknown access");
}
void test_reject_text_tag_unknown_word_order(void) {
  assert_tags_rejected_exact(
      "[{\"tagId\":1,\"topic\":\"t\",\"dataType\":\"TAG_UINT16\","
      "\"modbus\":{\"wordOrder\":\"X\"}}]",
      "tag 1: unknown wordOrder");
}
// ADR 0019: a non-boolean acceptRetained rejects the save (strict), text
// without the "skipped" outcome.
void test_reject_text_tag_accept_retained_not_boolean(void) {
  assert_tags_rejected_exact(
      "[{\"tagId\":1,\"topic\":\"t\",\"dataType\":\"TAG_UINT16\",\"topicType\":\"SUBSCRIBE\","
      "\"access\":\"READ_WRITE\",\"modbus\":{},\"acceptRetained\":\"true\"}]",
      "tag 1: acceptRetained not a boolean");
}
// TAG_ID_MAX (ISS-009 write-token bit): strict save rejects, no outcome suffix.
void test_reject_text_tag_id_above_max(void) {
  assert_tags_rejected_exact(
      "[{\"tagId\":2147483648,\"topic\":\"t\",\"dataType\":\"TAG_UINT16\",\"modbus\":{}}]",
      "tag[0]: tagId above 2147483647");
}
// ISS-003: a duplicate topic rejects the save (strict), text without outcome.
void test_reject_text_tag_duplicate_topic(void) {
  assert_tags_rejected_exact("[" TAG(1, "plant/cmd", "TAG_UINT16") "," TAG(2, "plant/cmd",
                                                                          "TAG_UINT16") "]",
                             "tag 2: duplicate topic");
  TEST_ASSERT_EQUAL_UINT16(1, result.faultTotal);
  TEST_ASSERT_EQUAL_UINT16(1, result.tagsSkipped);
}
// ISS-003: topic over 127 bytes or with '+'/'#' rejects the save (strict).
void test_reject_text_tag_topic_too_long(void) {
  char upload[512];
  char topic[129];
  memset(topic, 't', 128);
  topic[128] = '\0';
  snprintf(upload, sizeof(upload),
           "[{\"tagId\":1,\"topic\":\"%s\",\"dataType\":\"TAG_UINT16\",\"modbus\":{}}]", topic);
  assert_tags_rejected_exact(upload, "tag 1: topic longer than 127 chars");
}
void test_reject_text_tag_topic_wildcard(void) {
  assert_tags_rejected_exact("[" TAG(1, "plant/+/t", "TAG_UINT16") "]",
                             "tag 1: topic contains MQTT wildcard (+ or #)");
  assert_tags_rejected_exact("[" TAG(1, "plant/#", "TAG_UINT16") "]",
                             "tag 1: topic contains MQTT wildcard (+ or #)");
}
void test_reject_text_tag_duplicate_topic_publish_and_subscribe(void) {
  assert_tags_rejected_exact(
      "[" TAG(1, "plant/t", "TAG_UINT16") ","
      "{\"tagId\":2,\"topic\":\"plant/t\",\"topicType\":\"SUBSCRIBE\",\"access\":\"READ_WRITE\","
      "\"dataType\":\"TAG_UINT16\",\"modbus\":{\"functionCode\":6}}]",
      "tag 2: duplicate topic");
}
void test_commit_tags_topics_differing_in_case_accepted(void) {
  fake_fs_put(CONFIG_TAGS_PATH, kTagsOld);
  const char* upload = "[" TAG(1, "Plant/T", "TAG_UINT16") "," TAG(2, "plant/t", "TAG_UINT16") "]";
  TEST_ASSERT_EQUAL(SYS_OK, upload_and_commit_tags(upload));
  TEST_ASSERT_EQUAL_UINT16(0, result.faultTotal);
}
void test_reject_text_tags_bad_json(void) {
  assert_tags_rejected_exact("[{", "tag_config.json: bad JSON (IncompleteInput)");
}
void test_reject_text_tags_root_not_array(void) {
  assert_tags_rejected_exact("{}", "tag_config.json: root not an array");
}
void test_reject_text_tags_empty(void) {
  assert_tags_rejected_exact("", "tag_config.json: missing or empty");
}
void test_reject_text_tags_too_large(void) {
  size_t n = CONFIG_TAGS_MAX_BYTES + 1;
  char* big = (char*)malloc(n + 1);
  TEST_ASSERT_NOT_NULL(big);
  memset(big, ' ', n);
  big[n] = '\0';
  assert_tags_rejected_exact(big, "tag_config.json: larger than 262144 bytes");
  free(big);
}
void test_reject_text_tags_string_too_big(void) {
  char* bad = tags_with_overlong_name();
  assert_tags_rejected_exact(bad, "tag_config.json: string or document too big");
  free(bad);
}
void test_reject_text_tags_more_than_65535(void) {
  // 65536 empty objects ("{}," = 3 bytes each, ~192 KB): the cap applies.
  size_t count = 65536, n = 2 + count * 3;
  char* buf = (char*)malloc(n + 1);
  TEST_ASSERT_NOT_NULL(buf);
  size_t pos = 0;
  buf[pos++] = '[';
  for (size_t i = 0; i < count; i++) {
    if (i) buf[pos++] = ',';
    buf[pos++] = '{';
    buf[pos++] = '}';
  }
  buf[pos++] = ']';
  buf[pos] = '\0';
  assert_tags_rejected_exact(buf, "tag_config.json: more than 65535 tags");
  free(buf);
}
void test_reject_text_tags_memory(void) {
  fake_fs_put(CONFIG_TAGS_PATH, kTagsOld);
  config_set_parse_memory_limit(64);
  sys_status_t rc = upload_and_commit_tags(kTagsNew);
  config_set_parse_memory_limit(0);
  TEST_ASSERT_EQUAL(SYS_ERR_NO_MEMORY, rc);
  TEST_ASSERT_TRUE(result_has_exact("tag_config.json: not enough memory to parse"));
  assert_no_outcome_suffix(&result);
}

/* ----------------------------------------------------- SERIAL_8N2 (portal) */

void test_serial_8n2_parses_at_boot(void) {
  fake_fs_put(CONFIG_SYSTEM_PATH, sys_new_with("SERIAL_8E1", "SERIAL_8N2"));
  boot_system();
  TEST_ASSERT_EQUAL(CONFIG_SERIAL_8N2, sys.modbus.serialConfig);
  TEST_ASSERT_EQUAL_UINT16(0, st.faultTotal);
}

void test_serial_8n2_accepted_by_save(void) {
  char text[1024];
  strcpy(text, sys_new_with("SERIAL_8E1", "SERIAL_8N2"));
  fake_fs_put(CONFIG_SYSTEM_PATH, kSysOld);
  TEST_ASSERT_EQUAL(SYS_OK, save_system(text));
  assert_live_system(text, kSysOld);
}

void test_serial_enum_values_are_stable(void) {
  // Appended, never renumbered.
  TEST_ASSERT_EQUAL(0, CONFIG_SERIAL_8N1);
  TEST_ASSERT_EQUAL(1, CONFIG_SERIAL_8E1);
  TEST_ASSERT_EQUAL(2, CONFIG_SERIAL_8O1);
  TEST_ASSERT_EQUAL(3, CONFIG_SERIAL_8N2);
}

void test_serial_unknown_value_fault_at_boot(void) {
  fake_fs_put(CONFIG_SYSTEM_PATH, sys_new_with("SERIAL_8E1", "SERIAL_7N1"));
  boot_system();
  TEST_ASSERT_EQUAL(CONFIG_SERIAL_8N1, sys.modbus.serialConfig);  // field default
  TEST_ASSERT_EQUAL_UINT16(1, st.faultTotal);
  TEST_ASSERT_EQUAL_STRING("system: modbus.serialConfig unknown value, default used",
                           st.faults[0]);
}

void test_serial_unknown_value_rejected_by_save(void) {
  assert_system_rejected_exact("SERIAL_8E1", "SERIAL_7N1",
                               "system: modbus.serialConfig unknown value");
}

/* ----------------------------------------------- more power-cut coverage */

void test_tags_power_cut_with_corrupt_main_loads_backup_or_new(void) {
  // Ops: upload write, read .tmp, read main, exists main, remove main, rename = 6.
  for (int n = 0; n <= 6; n++) {
    setUp();
    fake_fs_put(CONFIG_TAGS_PATH, "[{\"tagId\":1,");
    fake_fs_put(CONFIG_TAGS_BAK_PATH, kTagsOld);
    gFakeFs.crashAfter = n;
    (void)upload_and_commit_tags(kTagsNew);
    boot_tags();
    char msg[48];
    snprintf(msg, sizeof(msg), "cut after %d ops", n);
    bool isNew = tags_equal(&tags, kTagsNew);
    TEST_ASSERT_TRUE_MESSAGE(isNew || tags_equal(&tags, kTagsOld), msg);
    TEST_ASSERT_EQUAL_MESSAGE(n >= 6, isNew, msg);
    TEST_ASSERT_EQUAL_MESSAGE(!isNew, st.tagsFromBackup, msg);
    TEST_ASSERT_FALSE_MESSAGE(fake_fs_has(CONFIG_TAGS_TMP_PATH), msg);
  }
}

// Leaves the fake FS as a system save over OLD (with an OLDER .bak) cut
// after `n` operations.
static void make_cut_save_state(int n) {
  setUp();
  fake_fs_put(CONFIG_SYSTEM_PATH, kSysOld);
  fake_fs_put(CONFIG_SYSTEM_BAK_PATH, kSysOlder);
  gFakeFs.crashAfter = n;
  (void)save_system(kSysNew);
}

// The boot loader only removes .tmp and reads; a power cut during boot (e.g.
// right after removing .tmp) must not change what the next boot loads.
void test_power_cut_during_boot_gives_same_result_next_boot(void) {
  for (int n = 0; n <= SYSTEM_SAVE_OPS; n++) {
    make_cut_save_state(n);
    boot_system();
    config_system_t expect = sys;
    bool expectBak = st.systemFromBackup;

    // Boot operations: exists .tmp, remove .tmp, read main, read .bak.
    for (int k = 0; k <= 4; k++) {
      make_cut_save_state(n);
      fake_fs_reboot();
      gFakeFs.crashAfter = k;
      config_status_reset(&st);
      config_store_load_system(&kFakeFsOps, &sys, &st);  // cut during boot
      boot_system();                                      // next boot
      char msg[64];
      snprintf(msg, sizeof(msg), "save cut %d, boot cut %d", n, k);
      TEST_ASSERT_EQUAL_MEMORY_MESSAGE(&expect, &sys, sizeof(expect), msg);
      TEST_ASSERT_EQUAL_MESSAGE(expectBak, st.systemFromBackup, msg);
      TEST_ASSERT_FALSE_MESSAGE(fake_fs_has(CONFIG_SYSTEM_TMP_PATH), msg);
    }
  }
}

/* ------------------------------------------------- tag upload tracking */

void test_upload_accept_without_start_is_invalid_state(void) {
  config_tags_upload_t u;
  memset(&u, 0, sizeof(u));
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_STATE, config_tags_upload_accept(&u, 1));
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_STATE, config_tags_upload_abort(&u));
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_STATE, config_tags_upload_finish(&u, &result));
  TEST_ASSERT_TRUE(has_file_fault(&result, "tag_config.json: save failed, no upload started"));
}

void test_upload_exact_limit_accepted(void) {
  config_tags_upload_t u;
  config_tags_upload_start(&u);
  TEST_ASSERT_EQUAL(SYS_OK, config_tags_upload_accept(&u, CONFIG_TAGS_MAX_BYTES - 1));
  config_tags_upload_wrote(&u, CONFIG_TAGS_MAX_BYTES - 1, CONFIG_TAGS_MAX_BYTES - 1);
  TEST_ASSERT_EQUAL(SYS_OK, config_tags_upload_accept(&u, 1));
  config_tags_upload_wrote(&u, 1, 1);
  TEST_ASSERT_EQUAL(SYS_OK, config_tags_upload_accept(&u, 0));
  TEST_ASSERT_EQUAL(SYS_OK, config_tags_upload_finish(&u, &result));
  TEST_ASSERT_EQUAL_UINT16(0, result.faultTotal);
  TEST_ASSERT_FALSE(u.active);
}

void test_upload_over_limit_is_sticky_and_rejected(void) {
  config_tags_upload_t u;
  config_tags_upload_start(&u);
  TEST_ASSERT_EQUAL(SYS_OK, config_tags_upload_accept(&u, CONFIG_TAGS_MAX_BYTES));
  config_tags_upload_wrote(&u, CONFIG_TAGS_MAX_BYTES, CONFIG_TAGS_MAX_BYTES);
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, config_tags_upload_accept(&u, 1));
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, config_tags_upload_accept(&u, 0));  // sticky
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, config_tags_upload_finish(&u, &result));
  TEST_ASSERT_TRUE(has_file_fault(&result, "tag_config.json: larger than 262144 bytes"));
  TEST_ASSERT_FALSE(u.active);
}

void test_upload_huge_chunk_does_not_overflow(void) {
  config_tags_upload_t u;
  config_tags_upload_start(&u);
  config_tags_upload_wrote(&u, 10, 10);
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, config_tags_upload_accept(&u, (size_t)-1));
}

void test_upload_short_write_is_sticky_and_fails(void) {
  config_tags_upload_t u;
  config_tags_upload_start(&u);
  TEST_ASSERT_EQUAL(SYS_OK, config_tags_upload_accept(&u, 10));
  config_tags_upload_wrote(&u, 10, 4);
  TEST_ASSERT_EQUAL(SYS_ERR_FAIL, config_tags_upload_accept(&u, 1));
  TEST_ASSERT_EQUAL(SYS_ERR_FAIL, config_tags_upload_finish(&u, &result));
  TEST_ASSERT_TRUE(
      has_file_fault(&result, "tag_config.json: save failed, cannot write temp file"));
}

void test_upload_abort_ends_upload(void) {
  config_tags_upload_t u;
  config_tags_upload_start(&u);
  TEST_ASSERT_EQUAL(SYS_OK, config_tags_upload_abort(&u));
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_STATE, config_tags_upload_abort(&u));
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_STATE, config_tags_upload_accept(&u, 1));
}

void test_upload_finish_null_result_keeps_upload_open(void) {
  config_tags_upload_t u;
  config_tags_upload_start(&u);
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, config_tags_upload_finish(&u, NULL));
  TEST_ASSERT_TRUE(u.active);
}

void test_upload_finish_does_not_call_fault_hook(void) {
  config_set_fault_hook(count_hook);
  config_tags_upload_t u;
  config_tags_upload_start(&u);
  config_tags_upload_wrote(&u, 2, 1);
  TEST_ASSERT_EQUAL(SYS_ERR_FAIL, config_tags_upload_finish(&u, &result));
  TEST_ASSERT_EQUAL_INT(0, hookCalls);
  TEST_ASSERT_TRUE(config_get_fault_hook() == count_hook);
}

/* ------------------------------------- save lock and abandoned uploads */

static config_save_lock_t lk;

static uint32_t begin_upload(uint32_t now) {
  uint32_t id = 0;
  bool reclaimed = true;
  TEST_ASSERT_EQUAL(SYS_OK, config_lock_take(&lk, CONFIG_LOCK_UPLOAD, now, &id, &reclaimed));
  TEST_ASSERT_FALSE(reclaimed);
  TEST_ASSERT_NOT_EQUAL(0, id);
  config_lock_leave_upload(&lk, id, now, false);  // end of the begin call
  return id;
}

static sys_status_t take_save(uint32_t now, bool* reclaimed) {
  return config_lock_take(&lk, CONFIG_LOCK_SAVE, now, NULL, reclaimed);
}

void test_lock_save_take_and_release(void) {
  memset(&lk, 0, sizeof(lk));
  bool reclaimed = true;
  TEST_ASSERT_EQUAL(SYS_OK, take_save(0, &reclaimed));
  TEST_ASSERT_FALSE(reclaimed);
  TEST_ASSERT_EQUAL(SYS_ERR_BUSY, take_save(0, &reclaimed));
  config_lock_release(&lk);
  TEST_ASSERT_EQUAL(SYS_OK, take_save(0, &reclaimed));
}

void test_lock_bad_args(void) {
  memset(&lk, 0, sizeof(lk));
  bool reclaimed;
  uint32_t id;
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM,
                    config_lock_take(NULL, CONFIG_LOCK_SAVE, 0, NULL, &reclaimed));
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, config_lock_take(&lk, CONFIG_LOCK_SAVE, 0, NULL, NULL));
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM,
                    config_lock_take(&lk, CONFIG_LOCK_UPLOAD, 0, NULL, &reclaimed));
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM,
                    config_lock_take(&lk, CONFIG_LOCK_FREE, 0, &id, &reclaimed));
  TEST_ASSERT_EQUAL(CONFIG_LOCK_FREE, lk.owner);
}

void test_lock_upload_not_stale_is_busy(void) {
  memset(&lk, 0, sizeof(lk));
  (void)begin_upload(1000);
  bool reclaimed;
  uint32_t id2;
  TEST_ASSERT_EQUAL(SYS_ERR_BUSY, take_save(1000 + CONFIG_UPLOAD_STALE_MS - 1, &reclaimed));
  TEST_ASSERT_EQUAL(SYS_ERR_BUSY, config_lock_take(&lk, CONFIG_LOCK_UPLOAD,
                                                   1000 + CONFIG_UPLOAD_STALE_MS - 1, &id2,
                                                   &reclaimed));
}

void test_lock_stale_upload_taken_over_by_begin(void) {
  memset(&lk, 0, sizeof(lk));
  uint32_t oldId = begin_upload(1000);
  // The abandoned upload left a partial .tmp behind.
  fake_fs_put(CONFIG_TAGS_PATH, kTagsOld);
  fake_fs_put(CONFIG_TAGS_TMP_PATH, "[{\"tagId\":1,");

  uint32_t newId = 0;
  bool reclaimed = false;
  TEST_ASSERT_EQUAL(SYS_OK, config_lock_take(&lk, CONFIG_LOCK_UPLOAD,
                                             1000 + CONFIG_UPLOAD_STALE_MS, &newId, &reclaimed));
  TEST_ASSERT_TRUE(reclaimed);
  TEST_ASSERT_NOT_EQUAL(oldId, newId);
  config_store_discard_tags(&kFakeFsOps);  // what config_service does on reclaim
  TEST_ASSERT_FALSE(fake_fs_has(CONFIG_TAGS_TMP_PATH));
  TEST_ASSERT_TRUE(lk.upload.active);
  TEST_ASSERT_EQUAL_size_t(0, lk.upload.bytes);  // fresh bookkeeping
  config_lock_leave_upload(&lk, newId, 1000 + CONFIG_UPLOAD_STALE_MS, false);

  // Late calls from the old owner (write / commit / discard all enter first).
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_STATE, config_lock_enter_upload(&lk, oldId, 40000));
  // The new owner is unaffected, also by a stray leave with the old id.
  TEST_ASSERT_EQUAL(SYS_OK, config_lock_enter_upload(&lk, newId, 40000));
  config_lock_leave_upload(&lk, oldId, 40000, true);
  TEST_ASSERT_TRUE(lk.inCall);
  TEST_ASSERT_EQUAL(CONFIG_LOCK_UPLOAD, lk.owner);
  config_lock_leave_upload(&lk, newId, 40000, true);
  TEST_ASSERT_EQUAL(CONFIG_LOCK_FREE, lk.owner);
}

void test_lock_stale_upload_taken_over_by_save(void) {
  memset(&lk, 0, sizeof(lk));
  uint32_t oldId = begin_upload(0);
  fake_fs_put(CONFIG_SYSTEM_PATH, kSysOld);
  fake_fs_put(CONFIG_TAGS_TMP_PATH, "[{\"tagId\":1,");

  bool reclaimed = false;
  TEST_ASSERT_EQUAL(SYS_ERR_BUSY, take_save(CONFIG_UPLOAD_STALE_MS - 1, &reclaimed));
  TEST_ASSERT_EQUAL(SYS_OK, take_save(CONFIG_UPLOAD_STALE_MS, &reclaimed));
  TEST_ASSERT_TRUE(reclaimed);
  TEST_ASSERT_FALSE(lk.upload.active);
  config_store_discard_tags(&kFakeFsOps);
  TEST_ASSERT_EQUAL(SYS_OK, save_system(kSysNew));  // the save proceeds
  assert_live_system(kSysNew, kSysOld);
  TEST_ASSERT_FALSE(fake_fs_has(CONFIG_TAGS_TMP_PATH));

  // Old owner's write/commit while the save holds the lock, and after it.
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_STATE, config_lock_enter_upload(&lk, oldId, 40000));
  config_lock_release(&lk);
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_STATE, config_lock_enter_upload(&lk, oldId, 40000));
  // A late leave from the old owner does not disturb the lock either.
  config_lock_leave_upload(&lk, oldId, 40000, true);
  TEST_ASSERT_EQUAL(CONFIG_LOCK_FREE, lk.owner);
}

void test_lock_activity_keeps_upload_alive(void) {
  memset(&lk, 0, sizeof(lk));
  uint32_t id = begin_upload(0);
  TEST_ASSERT_EQUAL(SYS_OK, config_lock_enter_upload(&lk, id, 20000));  // a write
  config_lock_leave_upload(&lk, id, 25000, false);  // that took 5 s
  bool reclaimed;
  TEST_ASSERT_EQUAL(SYS_ERR_BUSY, take_save(25000 + CONFIG_UPLOAD_STALE_MS - 1, &reclaimed));
  TEST_ASSERT_EQUAL(SYS_OK, take_save(25000 + CONFIG_UPLOAD_STALE_MS, &reclaimed));
  TEST_ASSERT_TRUE(reclaimed);
}

void test_lock_upload_in_call_is_never_reclaimed(void) {
  memset(&lk, 0, sizeof(lk));
  uint32_t id = begin_upload(0);
  TEST_ASSERT_EQUAL(SYS_OK, config_lock_enter_upload(&lk, id, 10));  // write blocks...
  bool reclaimed;
  TEST_ASSERT_EQUAL(SYS_ERR_BUSY, take_save(1000000, &reclaimed));
  TEST_ASSERT_EQUAL(SYS_ERR_BUSY, config_lock_enter_upload(&lk, id, 1000000));  // no nesting
  config_lock_leave_upload(&lk, id, 1000000, false);  // ... and finishes
  TEST_ASSERT_EQUAL(SYS_ERR_BUSY, take_save(1000000 + CONFIG_UPLOAD_STALE_MS - 1, &reclaimed));
  TEST_ASSERT_EQUAL(SYS_OK, take_save(1000000 + CONFIG_UPLOAD_STALE_MS, &reclaimed));
}

void test_lock_begin_call_is_never_reclaimed(void) {
  memset(&lk, 0, sizeof(lk));
  uint32_t id = 0;
  bool reclaimed;
  TEST_ASSERT_EQUAL(SYS_OK, config_lock_take(&lk, CONFIG_LOCK_UPLOAD, 0, &id, &reclaimed));
  // Begin still running (creating the .tmp).
  TEST_ASSERT_EQUAL(SYS_ERR_BUSY, take_save(1000000, &reclaimed));
}

void test_lock_save_is_never_reclaimed(void) {
  memset(&lk, 0, sizeof(lk));
  bool reclaimed;
  TEST_ASSERT_EQUAL(SYS_OK, take_save(0, &reclaimed));
  uint32_t id;
  TEST_ASSERT_EQUAL(SYS_ERR_BUSY,
                    config_lock_take(&lk, CONFIG_LOCK_UPLOAD, 1000000000u, &id, &reclaimed));
  TEST_ASSERT_EQUAL(SYS_ERR_BUSY, take_save(1000000000u, &reclaimed));
}

void test_lock_stale_check_survives_millis_wraparound(void) {
  memset(&lk, 0, sizeof(lk));
  const uint32_t start = 0xFFFFF000u;  // 4096 ms before the counter wraps
  (void)begin_upload(start);
  bool reclaimed;
  TEST_ASSERT_EQUAL(SYS_ERR_BUSY, take_save(0x00000100u, &reclaimed));  // 4352 ms later
  TEST_ASSERT_EQUAL(SYS_ERR_BUSY, take_save(start + CONFIG_UPLOAD_STALE_MS - 1, &reclaimed));
  TEST_ASSERT_EQUAL(SYS_OK, take_save(start + CONFIG_UPLOAD_STALE_MS, &reclaimed));  // wrapped
  TEST_ASSERT_TRUE(reclaimed);
}

// now earlier than the last activity (a racing timestamp, or an age beyond
// 2^31 ms that looks negative): never stale at that moment. The activity
// time is re-anchored to now, so the upload becomes reclaimable 30 s later
// instead of staying BUSY for up to ~24.8 days.
void test_lock_negative_age_is_not_stale(void) {
  memset(&lk, 0, sizeof(lk));
  (void)begin_upload(100000);
  bool reclaimed;
  TEST_ASSERT_EQUAL(SYS_ERR_BUSY, take_save(99999, &reclaimed));
  TEST_ASSERT_EQUAL(SYS_ERR_BUSY, take_save(50000, &reclaimed));
  TEST_ASSERT_EQUAL(SYS_ERR_BUSY, take_save(50000 + CONFIG_UPLOAD_STALE_MS - 1, &reclaimed));
  TEST_ASSERT_EQUAL(SYS_OK, take_save(50000 + CONFIG_UPLOAD_STALE_MS, &reclaimed));
  TEST_ASSERT_TRUE(reclaimed);
}

// An abandoned upload first seen after more than 2^31 ms (its age looks
// negative) is reclaimable 30 s later, not ~24.8 days later.
void test_lock_very_old_upload_reclaimable_after_reanchor(void) {
  memset(&lk, 0, sizeof(lk));
  (void)begin_upload(1000);
  const uint32_t now = 1000 + 0x80000000u + 5000;  // ~24.8 days + 5 s later
  bool reclaimed;
  TEST_ASSERT_EQUAL(SYS_ERR_BUSY, take_save(now, &reclaimed));
  TEST_ASSERT_EQUAL(SYS_OK, take_save(now + CONFIG_UPLOAD_STALE_MS, &reclaimed));
  TEST_ASSERT_TRUE(reclaimed);
}

void test_lock_upload_ids_are_never_zero_or_reused_in_a_row(void) {
  memset(&lk, 0, sizeof(lk));
  lk.nextId = UINT32_MAX;
  uint32_t a = begin_upload(0);
  TEST_ASSERT_EQUAL_UINT32(1, a);
  config_lock_leave_upload(&lk, a, 0, true);
  uint32_t b = begin_upload(0);
  TEST_ASSERT_NOT_EQUAL(a, b);
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_STATE, config_lock_enter_upload(&lk, 0, 0));
}

void test_lock_ended_upload_frees_lock(void) {
  memset(&lk, 0, sizeof(lk));
  uint32_t id = begin_upload(0);
  TEST_ASSERT_EQUAL(SYS_OK, config_lock_enter_upload(&lk, id, 5));  // commit
  config_lock_leave_upload(&lk, id, 6, true);
  TEST_ASSERT_EQUAL(CONFIG_LOCK_FREE, lk.owner);
  TEST_ASSERT_FALSE(lk.upload.active);
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_STATE, config_lock_enter_upload(&lk, id, 7));  // 2nd commit
  bool reclaimed = true;
  TEST_ASSERT_EQUAL(SYS_OK, take_save(7, &reclaimed));
  TEST_ASSERT_FALSE(reclaimed);
}

/* ------------------------------------------------- parse: save strictness */

void test_parse_for_save_complete_file_has_no_faults(void) {
  TEST_ASSERT_EQUAL(SYS_OK, config_parse_system_for_save(kSysNew, strlen(kSysNew), &sys, &st));
  TEST_ASSERT_EQUAL_UINT16(0, st.faultTotal);
}

void test_parse_for_boot_empty_object_has_no_faults(void) {
  // Boot stays tolerant: the save-only section check does not apply.
  TEST_ASSERT_EQUAL(SYS_OK, config_parse_system("{}", 2, &sys, &st));
  TEST_ASSERT_EQUAL_UINT16(0, st.faultTotal);
}

/* ------------------------------------------------------------ legacy files */

void test_legacy_portal_removed_once(void) {
  fake_fs_put(CONFIG_LEGACY_PORTAL_PATH, "<html></html>");
  fake_fs_put(CONFIG_SYSTEM_PATH, kSysOld);
  fake_fs_put(CONFIG_SYSTEM_BAK_PATH, kSysOlder);
  fake_fs_put(CONFIG_TAGS_PATH, kTagsOld);
  TEST_ASSERT_EQUAL(CONFIG_LEGACY_REMOVED, config_store_remove_legacy(&kFakeFsOps));
  TEST_ASSERT_FALSE(fake_fs_has(CONFIG_LEGACY_PORTAL_PATH));
  // Configuration files are untouched.
  TEST_ASSERT_EQUAL_STRING(kSysOld, fake_fs_get(CONFIG_SYSTEM_PATH));
  TEST_ASSERT_EQUAL_STRING(kSysOlder, fake_fs_get(CONFIG_SYSTEM_BAK_PATH));
  TEST_ASSERT_EQUAL_STRING(kTagsOld, fake_fs_get(CONFIG_TAGS_PATH));
  // Second boot: nothing left to remove.
  TEST_ASSERT_EQUAL(CONFIG_LEGACY_NONE, config_store_remove_legacy(&kFakeFsOps));
}

void test_legacy_none_when_absent(void) {
  fake_fs_put(CONFIG_SYSTEM_PATH, kSysOld);
  TEST_ASSERT_EQUAL(CONFIG_LEGACY_NONE, config_store_remove_legacy(&kFakeFsOps));
  TEST_ASSERT_EQUAL_STRING("exists /index.html;", gFakeFs.log);  // only checked
  TEST_ASSERT_TRUE(fake_fs_has(CONFIG_SYSTEM_PATH));
}

void test_legacy_remove_failure_reported(void) {
  fake_fs_put(CONFIG_LEGACY_PORTAL_PATH, "<html></html>");
  gFakeFs.failOp = 1;  // op 0 exists, op 1 remove
  TEST_ASSERT_EQUAL(CONFIG_LEGACY_FAILED, config_store_remove_legacy(&kFakeFsOps));
  TEST_ASSERT_TRUE(fake_fs_has(CONFIG_LEGACY_PORTAL_PATH));
}

void test_legacy_null_ops(void) {
  TEST_ASSERT_EQUAL(CONFIG_LEGACY_NONE, config_store_remove_legacy(NULL));
}

void test_legacy_records_no_fault(void) {
  fake_fs_put(CONFIG_LEGACY_PORTAL_PATH, "<html></html>");
  config_set_fault_hook(count_hook);
  hookCalls = 0;
  config_store_remove_legacy(&kFakeFsOps);
  config_set_fault_hook(NULL);
  TEST_ASSERT_EQUAL_INT(0, hookCalls);
}

/* ------------------------------------------- defaults boot (ADR 0022, ISS-042) */

// Every config file (main, .bak, .tmp) present; main of each is the file
// that "crashed" the gateway.
static const char* const kCrashSys = "{\"wifi\":{\"ssid\":\"crash\"";
static const char* const kCrashTags = "[{\"tagId\":";

static void put_all_config_files(void) {
  fake_fs_put(CONFIG_SYSTEM_PATH, kCrashSys);
  fake_fs_put(CONFIG_SYSTEM_BAK_PATH, kSysOld);
  fake_fs_put(CONFIG_SYSTEM_TMP_PATH, kSysOlder);
  fake_fs_put(CONFIG_TAGS_PATH, kCrashTags);
  fake_fs_put(CONFIG_TAGS_BAK_PATH, kTagsOld);
  fake_fs_put(CONFIG_TAGS_TMP_PATH, kTagsOlder);
}

static void assert_all_config_files_untouched(void) {
  TEST_ASSERT_EQUAL_STRING(kCrashSys, fake_fs_get(CONFIG_SYSTEM_PATH));
  TEST_ASSERT_EQUAL_STRING(kSysOld, fake_fs_get(CONFIG_SYSTEM_BAK_PATH));
  TEST_ASSERT_EQUAL_STRING(kSysOlder, fake_fs_get(CONFIG_SYSTEM_TMP_PATH));
  TEST_ASSERT_EQUAL_STRING(kCrashTags, fake_fs_get(CONFIG_TAGS_PATH));
  TEST_ASSERT_EQUAL_STRING(kTagsOld, fake_fs_get(CONFIG_TAGS_BAK_PATH));
  TEST_ASSERT_EQUAL_STRING(kTagsOlder, fake_fs_get(CONFIG_TAGS_TMP_PATH));
}

void test_defaults_boot_reads_no_file_and_leaves_files_untouched(void) {
  put_all_config_files();
  config_store_load_defaults_boot(&sys, &tags, &st);
  TEST_ASSERT_EQUAL_INT_MESSAGE(0, gFakeFs.opCount, gFakeFs.log);
  assert_all_config_files_untouched();
}

void test_defaults_boot_gives_defaults_without_station(void) {
  put_all_config_files();
  config_store_load_defaults_boot(&sys, &tags, &st);

  config_system_t expect;
  config_system_defaults(&expect);
  expect.wifi.ssid[0] = '\0';  // the only difference: no Wi-Fi station
  TEST_ASSERT_EQUAL_MEMORY(&expect, &sys, sizeof(expect));
  TEST_ASSERT_EQUAL_STRING("", sys.wifi.ssid);
  // Recovery login of ADR 0022.
  TEST_ASSERT_EQUAL_STRING("admin", sys.portalUsername);
  TEST_ASSERT_EQUAL_STRING("admin", sys.portalPassword);
  TEST_ASSERT_NULL(tags.tags);
  TEST_ASSERT_EQUAL_UINT16(0, tags.count);
}

void test_defaults_boot_status_and_fault_texts(void) {
  config_set_fault_hook(count_hook);
  config_store_load_defaults_boot(&sys, &tags, &st);
  config_set_fault_hook(NULL);

  TEST_ASSERT_EQUAL(CONFIG_SOURCE_DEFAULTS, st.systemSource);
  TEST_ASSERT_EQUAL(CONFIG_SOURCE_DEFAULTS, st.tagsSource);
  TEST_ASSERT_FALSE(st.systemFromBackup);
  TEST_ASSERT_FALSE(st.tagsFromBackup);
  TEST_ASSERT_EQUAL_UINT16(0, st.tagsLoaded);
  TEST_ASSERT_EQUAL_UINT16(0, st.tagsSkipped);
  TEST_ASSERT_TRUE(config_has_faults(&st));
  TEST_ASSERT_EQUAL_UINT8(2, st.faultCount);
  TEST_ASSERT_EQUAL_UINT16(2, st.faultTotal);
  TEST_ASSERT_EQUAL_STRING("system_config.json: not read after crashes, defaults used",
                           st.faults[0]);
  TEST_ASSERT_EQUAL_STRING("tag_config.json: not read after crashes, 0 tags", st.faults[1]);
  TEST_ASSERT_TRUE(config_fault_is_file_level(st.faults[0]));
  TEST_ASSERT_TRUE(config_fault_is_file_level(st.faults[1]));
  TEST_ASSERT_EQUAL_INT(2, hookCalls);  // both logged once
}

void test_defaults_boot_faults_kept_after_mount_faults(void) {
  // A mount fault first (status not reset by the defaults boot).
  config_status_add_file_fault(&st, "LittleFS unreadable, not formatted");
  config_store_load_defaults_boot(&sys, &tags, &st);
  TEST_ASSERT_EQUAL_UINT8(3, st.faultCount);
  TEST_ASSERT_EQUAL_STRING("LittleFS unreadable, not formatted", st.faults[0]);
  TEST_ASSERT_TRUE(has_file_fault(&st, "system_config.json: not read after crashes"));
}

void test_defaults_boot_null_args_ignored(void) {
  config_store_load_defaults_boot(NULL, NULL, NULL);
  config_store_load_defaults_boot(&sys, NULL, NULL);
  TEST_ASSERT_EQUAL_STRING("", sys.wifi.ssid);
  TEST_ASSERT_EQUAL_STRING("admin", sys.portalUsername);
}

// The running defaults can be shown by GET /api/config and saved back once
// the user enters a station; the strict save rejects the empty ssid alone.
void test_defaults_boot_config_saved_back_needs_only_ssid(void) {
  config_store_load_defaults_boot(&sys, &tags, &st);
  config_status_t r;
  config_status_reset(&r);
  config_system_t out;
  // The defaults as the portal would send them, without a station.
  const char* json =
      "{\"wifi\":{\"ssid\":\"\",\"password\":\"\"},\"mqtt\":{\"broker\":\"b\",\"port\":1883},"
      "\"modbus\":{},\"acquisition\":{},\"publisher\":{},"
      "\"portal\":{\"username\":\"admin\",\"password\":\"admin\"}}";
  config_parse_system_for_save(json, strlen(json), &out, &r);
  TEST_ASSERT_EQUAL_UINT16(1, r.faultTotal);
  TEST_ASSERT_TRUE(has_fault(&r, "system: wifi.ssid empty"));
}

void test_defaults_boot_save_system_never_reads_current_file(void) {
  put_all_config_files();
  config_store_load_defaults_boot(&sys, &tags, &st);
  fake_fs_reboot();  // clear the log
  TEST_ASSERT_EQUAL(SYS_OK, save_system(kSysNew));
  TEST_ASSERT_EQUAL_UINT16(0, result.faultTotal);
  TEST_ASSERT_NULL_MESSAGE(strstr(gFakeFs.log, "read " CONFIG_SYSTEM_PATH ";"), gFakeFs.log);
  TEST_ASSERT_NULL_MESSAGE(strstr(gFakeFs.log, "read " CONFIG_SYSTEM_BAK_PATH ";"), gFakeFs.log);
  TEST_ASSERT_NULL_MESSAGE(strstr(gFakeFs.log, "read " CONFIG_SYSTEM_CRASHED_PATH ";"),
                           gFakeFs.log);
  // The suspect main is never promoted to the backup: it is renamed aside.
  assert_live_system(kSysNew, kSysOld);
  TEST_ASSERT_EQUAL_STRING(kCrashSys, fake_fs_get(CONFIG_SYSTEM_CRASHED_PATH));
  TEST_ASSERT_TRUE(config_store_last_save_kept_crashed());
  // Tags untouched by a system save.
  TEST_ASSERT_EQUAL_STRING(kCrashTags, fake_fs_get(CONFIG_TAGS_PATH));
  TEST_ASSERT_FALSE(fake_fs_has(CONFIG_TAGS_CRASHED_PATH));
  // Next (normal) boot loads the new file.
  config_store_set_current_unread(false);
  boot_system();
  TEST_ASSERT_TRUE(system_equals(&sys, kSysNew));
  TEST_ASSERT_FALSE(st.systemFromBackup);
  TEST_ASSERT_EQUAL_STRING(kCrashSys, fake_fs_get(CONFIG_SYSTEM_CRASHED_PATH));  // kept
}

// Review scenario: the crash came from tag_config.json; the good system file
// (broker, credentials, Modbus) must stay recoverable after a system save.
void test_defaults_boot_save_keeps_good_main_as_crashed(void) {
  fake_fs_put(CONFIG_SYSTEM_PATH, kSysOld);     // good, in use before the crash
  fake_fs_put(CONFIG_SYSTEM_BAK_PATH, kSysOlder);
  config_store_load_defaults_boot(&sys, &tags, &st);
  fake_fs_reboot();
  TEST_ASSERT_EQUAL(SYS_OK, save_system(kSysNew));
  TEST_ASSERT_NULL_MESSAGE(strstr(gFakeFs.log, "read " CONFIG_SYSTEM_PATH ";"), gFakeFs.log);
  assert_live_system(kSysNew, kSysOlder);
  TEST_ASSERT_EQUAL_STRING(kSysOld, fake_fs_get(CONFIG_SYSTEM_CRASHED_PATH));
}

void test_defaults_boot_save_replaces_older_crashed(void) {
  fake_fs_put(CONFIG_SYSTEM_CRASHED_PATH, "older crashed generation");
  fake_fs_put(CONFIG_SYSTEM_PATH, kCrashSys);
  config_store_load_defaults_boot(&sys, &tags, &st);
  TEST_ASSERT_EQUAL(SYS_OK, save_system(kSysNew));
  TEST_ASSERT_EQUAL_STRING(kCrashSys, fake_fs_get(CONFIG_SYSTEM_CRASHED_PATH));
  TEST_ASSERT_EQUAL_STRING(kSysNew, fake_fs_get(CONFIG_SYSTEM_PATH));
}

void test_defaults_boot_second_save_keeps_crashed_file(void) {
  fake_fs_put(CONFIG_SYSTEM_PATH, kCrashSys);
  fake_fs_put(CONFIG_SYSTEM_BAK_PATH, kSysOld);
  config_store_load_defaults_boot(&sys, &tags, &st);
  TEST_ASSERT_EQUAL(SYS_OK, save_system(kSysOlder));
  // Second save on the same boot: main is this boot's validated file; it
  // becomes .bak as on a normal boot, the unread file stays in .crashed.
  TEST_ASSERT_EQUAL(SYS_OK, save_system(kSysNew));
  TEST_ASSERT_FALSE(config_store_last_save_kept_crashed());
  assert_live_system(kSysNew, kSysOlder);
  TEST_ASSERT_EQUAL_STRING(kCrashSys, fake_fs_get(CONFIG_SYSTEM_CRASHED_PATH));
}

void test_crashed_file_is_never_loaded_at_boot(void) {
  // Only .crashed exists (e.g. main and .bak lost): defaults, not .crashed.
  fake_fs_put(CONFIG_SYSTEM_CRASHED_PATH, kSysOld);
  fake_fs_put(CONFIG_TAGS_CRASHED_PATH, kTagsOld);
  boot_system();
  TEST_ASSERT_EQUAL(CONFIG_SOURCE_DEFAULTS, st.systemSource);
  TEST_ASSERT_NULL_MESSAGE(strstr(gFakeFs.log, ".crashed"), gFakeFs.log);
  boot_tags();
  TEST_ASSERT_EQUAL(CONFIG_SOURCE_DEFAULTS, st.tagsSource);
  TEST_ASSERT_EQUAL_UINT16(0, tags.count);
  TEST_ASSERT_NULL_MESSAGE(strstr(gFakeFs.log, ".crashed"), gFakeFs.log);
  // Nor does a normal save touch it.
  fake_fs_put(CONFIG_SYSTEM_PATH, kSysOlder);
  TEST_ASSERT_EQUAL(SYS_OK, save_system(kSysNew));
  TEST_ASSERT_EQUAL_STRING(kSysOld, fake_fs_get(CONFIG_SYSTEM_CRASHED_PATH));
  TEST_ASSERT_EQUAL_STRING(kTagsOld, fake_fs_get(CONFIG_TAGS_CRASHED_PATH));
  TEST_ASSERT_FALSE(config_store_last_save_kept_crashed());
}

void test_defaults_boot_final_rename_failure_puts_main_back(void) {
  fake_fs_put(CONFIG_SYSTEM_PATH, kCrashSys);
  fake_fs_put(CONFIG_SYSTEM_BAK_PATH, kSysOld);
  config_store_load_defaults_boot(&sys, &tags, &st);
  fake_fs_reboot();
  // Ops: write tmp, read tmp, exists main, remove .crashed, rename aside,
  // rename tmp -> main (op 5).
  gFakeFs.failOp = 5;
  TEST_ASSERT_EQUAL(SYS_ERR_FAIL, save_system(kSysNew));
  TEST_ASSERT_TRUE(has_file_fault(&result, "cannot rename temp file"));
  TEST_ASSERT_FALSE(config_store_last_save_kept_crashed());
  assert_live_system(kCrashSys, kSysOld);
  TEST_ASSERT_FALSE(fake_fs_has(CONFIG_SYSTEM_CRASHED_PATH));
}

void test_defaults_boot_crashed_remove_failure_changes_nothing(void) {
  fake_fs_put(CONFIG_SYSTEM_PATH, kCrashSys);
  fake_fs_put(CONFIG_SYSTEM_CRASHED_PATH, "older");
  config_store_load_defaults_boot(&sys, &tags, &st);
  fake_fs_reboot();
  gFakeFs.failOp = 3;  // remove .crashed
  TEST_ASSERT_EQUAL(SYS_ERR_FAIL, save_system(kSysNew));
  TEST_ASSERT_TRUE(has_file_fault(&result, "cannot remove old .crashed"));
  TEST_ASSERT_EQUAL_STRING(kCrashSys, fake_fs_get(CONFIG_SYSTEM_PATH));
  TEST_ASSERT_EQUAL_STRING("older", fake_fs_get(CONFIG_SYSTEM_CRASHED_PATH));
  TEST_ASSERT_FALSE(fake_fs_has(CONFIG_SYSTEM_TMP_PATH));
}

void test_defaults_boot_save_system_without_current_file(void) {
  fake_fs_put(CONFIG_SYSTEM_BAK_PATH, kSysOld);
  config_store_load_defaults_boot(&sys, &tags, &st);
  TEST_ASSERT_EQUAL(SYS_OK, save_system(kSysNew));
  assert_live_system(kSysNew, kSysOld);
  TEST_ASSERT_FALSE(fake_fs_has(CONFIG_SYSTEM_CRASHED_PATH));
  TEST_ASSERT_FALSE(config_store_last_save_kept_crashed());
}

void test_defaults_boot_save_system_still_strict(void) {
  put_all_config_files();
  config_store_load_defaults_boot(&sys, &tags, &st);
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, save_system("{}"));
  // Rejected: nothing changed except the (stale) .tmp, which the save owns.
  TEST_ASSERT_EQUAL_STRING(kCrashSys, fake_fs_get(CONFIG_SYSTEM_PATH));
  TEST_ASSERT_EQUAL_STRING(kSysOld, fake_fs_get(CONFIG_SYSTEM_BAK_PATH));
  TEST_ASSERT_FALSE(fake_fs_has(CONFIG_SYSTEM_TMP_PATH));
  TEST_ASSERT_FALSE(fake_fs_has(CONFIG_SYSTEM_CRASHED_PATH));
  TEST_ASSERT_FALSE(config_store_last_save_kept_crashed());
}

void test_defaults_boot_commit_tags_never_reads_current_file(void) {
  put_all_config_files();
  config_store_load_defaults_boot(&sys, &tags, &st);
  fake_fs_reboot();
  TEST_ASSERT_EQUAL(SYS_OK, upload_and_commit_tags(kTagsNew));
  TEST_ASSERT_NULL_MESSAGE(strstr(gFakeFs.log, "read " CONFIG_TAGS_PATH ";"), gFakeFs.log);
  assert_live_tags(kTagsNew, kTagsOld);
  TEST_ASSERT_EQUAL_STRING(kCrashTags, fake_fs_get(CONFIG_TAGS_CRASHED_PATH));
  TEST_ASSERT_TRUE(config_store_last_save_kept_crashed());
  TEST_ASSERT_EQUAL_STRING(kCrashSys, fake_fs_get(CONFIG_SYSTEM_PATH));
  TEST_ASSERT_FALSE(fake_fs_has(CONFIG_SYSTEM_CRASHED_PATH));
}

void test_defaults_boot_save_power_cut_loads_main_backup_or_new(void) {
  // The suspect main is valid here (kSysOlder), so the test can tell it, the
  // backup (kSysOld) and the new file apart; .crashed is never loaded.
  // Ops: write tmp, read tmp, exists main, remove .crashed, rename main ->
  // .crashed, rename tmp -> main = 6.
  for (int n = 0; n <= 6; n++) {
    setUp();
    fake_fs_put(CONFIG_SYSTEM_PATH, kSysOlder);
    fake_fs_put(CONFIG_SYSTEM_BAK_PATH, kSysOld);
    config_store_load_defaults_boot(&sys, &tags, &st);
    config_tag_list_free(&tags);
    gFakeFs.crashAfter = n;
    (void)save_system(kSysNew);
    char msg[48];
    snprintf(msg, sizeof(msg), "cut after %d ops", n);
    TEST_ASSERT_EQUAL_STRING_MESSAGE(kSysOld, fake_fs_get(CONFIG_SYSTEM_BAK_PATH), msg);
    // The next boot is a normal one.
    config_store_set_current_unread(false);
    boot_system();
    TEST_ASSERT_NULL_MESSAGE(strstr(gFakeFs.log, ".crashed"), msg);
    if (n <= 4) {
      // Cut before main was moved aside: the unchanged main (if it still
      // crashes, the streak returns the unit to defaults).
      TEST_ASSERT_TRUE_MESSAGE(system_equals(&sys, kSysOlder), msg);
      TEST_ASSERT_FALSE_MESSAGE(fake_fs_has(CONFIG_SYSTEM_CRASHED_PATH), msg);
    } else if (n == 5) {
      // Between the two renames: no main, the backup is loaded.
      TEST_ASSERT_TRUE_MESSAGE(system_equals(&sys, kSysOld), msg);
      TEST_ASSERT_TRUE_MESSAGE(st.systemFromBackup, msg);
      TEST_ASSERT_EQUAL_STRING_MESSAGE(kSysOlder, fake_fs_get(CONFIG_SYSTEM_CRASHED_PATH), msg);
    } else {
      TEST_ASSERT_TRUE_MESSAGE(system_equals(&sys, kSysNew), msg);
      TEST_ASSERT_EQUAL_STRING_MESSAGE(kSysOlder, fake_fs_get(CONFIG_SYSTEM_CRASHED_PATH), msg);
    }
    TEST_ASSERT_FALSE_MESSAGE(fake_fs_has(CONFIG_SYSTEM_TMP_PATH), msg);
  }
}

void test_defaults_boot_tags_power_cut_never_loads_crashed(void) {
  // Ops: write tmp (web step), read tmp, exists main, remove .crashed,
  // rename aside, rename tmp -> main = 6.
  for (int n = 0; n <= 6; n++) {
    setUp();
    fake_fs_put(CONFIG_TAGS_PATH, kTagsOlder);
    fake_fs_put(CONFIG_TAGS_BAK_PATH, kTagsOld);
    config_store_load_defaults_boot(&sys, &tags, &st);
    config_tag_list_free(&tags);
    gFakeFs.crashAfter = n;
    (void)upload_and_commit_tags(kTagsNew);
    char msg[48];
    snprintf(msg, sizeof(msg), "cut after %d ops", n);
    config_store_set_current_unread(false);
    boot_tags();
    TEST_ASSERT_NULL_MESSAGE(strstr(gFakeFs.log, ".crashed"), msg);
    const char* expect = n <= 4 ? kTagsOlder : (n == 5 ? kTagsOld : kTagsNew);
    TEST_ASSERT_TRUE_MESSAGE(tags_equal(&tags, expect), msg);
    TEST_ASSERT_EQUAL_STRING_MESSAGE(kTagsOld, fake_fs_get(CONFIG_TAGS_BAK_PATH), msg);
  }
}

void test_normal_boot_save_still_reads_current_file(void) {
  // A defaults boot earlier in the process must not leak: the flag is reset.
  config_store_load_defaults_boot(&sys, &tags, &st);
  config_store_set_current_unread(false);
  fake_fs_put(CONFIG_SYSTEM_PATH, kSysOld);
  TEST_ASSERT_EQUAL(SYS_OK, save_system(kSysNew));
  assert_live_system(kSysNew, kSysOld);  // usable main became the backup
  TEST_ASSERT_EQUAL_INT_MESSAGE(SYSTEM_SAVE_OPS, gFakeFs.opCount, gFakeFs.log);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_defaults_boot_reads_no_file_and_leaves_files_untouched);
  RUN_TEST(test_defaults_boot_gives_defaults_without_station);
  RUN_TEST(test_defaults_boot_status_and_fault_texts);
  RUN_TEST(test_defaults_boot_faults_kept_after_mount_faults);
  RUN_TEST(test_defaults_boot_null_args_ignored);
  RUN_TEST(test_defaults_boot_config_saved_back_needs_only_ssid);
  RUN_TEST(test_defaults_boot_save_system_never_reads_current_file);
  RUN_TEST(test_defaults_boot_save_keeps_good_main_as_crashed);
  RUN_TEST(test_defaults_boot_save_replaces_older_crashed);
  RUN_TEST(test_defaults_boot_second_save_keeps_crashed_file);
  RUN_TEST(test_crashed_file_is_never_loaded_at_boot);
  RUN_TEST(test_defaults_boot_final_rename_failure_puts_main_back);
  RUN_TEST(test_defaults_boot_crashed_remove_failure_changes_nothing);
  RUN_TEST(test_defaults_boot_save_system_without_current_file);
  RUN_TEST(test_defaults_boot_save_system_still_strict);
  RUN_TEST(test_defaults_boot_commit_tags_never_reads_current_file);
  RUN_TEST(test_defaults_boot_save_power_cut_loads_main_backup_or_new);
  RUN_TEST(test_defaults_boot_tags_power_cut_never_loads_crashed);
  RUN_TEST(test_normal_boot_save_still_reads_current_file);
  RUN_TEST(test_legacy_portal_removed_once);
  RUN_TEST(test_legacy_none_when_absent);
  RUN_TEST(test_legacy_remove_failure_reported);
  RUN_TEST(test_legacy_null_ops);
  RUN_TEST(test_legacy_records_no_fault);
  RUN_TEST(test_save_system_valid_moves_old_to_backup);
  RUN_TEST(test_save_system_replaces_older_backup);
  RUN_TEST(test_save_system_without_existing_file);
  RUN_TEST(test_save_system_works_when_rename_overwrites);
  RUN_TEST(test_save_system_does_not_call_fault_hook);
  RUN_TEST(test_save_system_rejects_invalid_json);
  RUN_TEST(test_save_system_rejects_non_object_root);
  RUN_TEST(test_save_system_rejects_empty_object_with_missing_sections);
  RUN_TEST(test_save_system_rejects_one_missing_section);
  RUN_TEST(test_save_system_rejects_wrong_type_field);
  RUN_TEST(test_save_system_rejects_out_of_range_field);
  RUN_TEST(test_save_system_rejects_empty);
  RUN_TEST(test_save_system_rejects_null_text);
  RUN_TEST(test_save_system_rejects_oversized);
  RUN_TEST(test_save_system_accepts_exact_size_limit);
  RUN_TEST(test_save_system_reject_removes_stale_tmp);
  RUN_TEST(test_save_system_silent_short_write_fails_and_keeps_old);
  RUN_TEST(test_save_system_write_failure_keeps_old);
  RUN_TEST(test_save_system_final_rename_failure_restores_old);
  RUN_TEST(test_save_system_every_single_op_failure_leaves_old);
  RUN_TEST(test_system_power_cut_at_every_step_loads_old_or_new);
  RUN_TEST(test_system_power_cut_during_tmp_write_loads_old);
  RUN_TEST(test_system_save_over_corrupt_main_keeps_good_backup);
  RUN_TEST(test_system_power_cut_with_corrupt_main_loads_backup_or_new);
  RUN_TEST(test_boot_system_main_valid);
  RUN_TEST(test_boot_system_corrupt_main_uses_backup);
  RUN_TEST(test_boot_system_missing_main_uses_backup);
  RUN_TEST(test_boot_system_oversized_main_uses_backup);
  RUN_TEST(test_boot_system_field_fault_in_main_does_not_use_backup);
  RUN_TEST(test_boot_system_main_without_sections_is_tolerated);
  RUN_TEST(test_boot_system_corrupt_main_no_backup_uses_defaults);
  RUN_TEST(test_boot_system_nothing_uses_defaults_like_before);
  RUN_TEST(test_boot_system_corrupt_main_and_backup_uses_defaults);
  RUN_TEST(test_boot_system_leftover_tmp_removed_and_ignored);
  RUN_TEST(test_boot_system_null_ops_uses_defaults);
  RUN_TEST(test_boot_system_backup_faults_follow_file_level_fault);
  RUN_TEST(test_commit_tags_valid_moves_old_to_backup);
  RUN_TEST(test_commit_tags_empty_array_is_valid);
  RUN_TEST(test_commit_tags_rejects_one_skipped_tag);
  RUN_TEST(test_commit_tags_rejects_defaulted_enum);
  RUN_TEST(test_commit_tags_rejects_invalid_json);
  RUN_TEST(test_commit_tags_rejects_object_root);
  RUN_TEST(test_commit_tags_rejects_empty_upload);
  RUN_TEST(test_commit_tags_rejects_missing_upload);
  RUN_TEST(test_commit_tags_rejects_oversized_upload);
  RUN_TEST(test_commit_tags_unreadable_upload_fails);
  RUN_TEST(test_discard_tags_removes_tmp);
  RUN_TEST(test_commit_tags_null_result_rejected);
  RUN_TEST(test_tags_power_cut_at_every_step_loads_old_or_new);
  RUN_TEST(test_tags_power_cut_during_upload_loads_old);
  RUN_TEST(test_tags_silent_short_upload_rejected);
  RUN_TEST(test_boot_tags_corrupt_main_uses_backup);
  RUN_TEST(test_boot_tags_skipped_tag_in_main_does_not_use_backup);
  RUN_TEST(test_boot_tags_corrupt_main_no_backup_zero_tags);
  RUN_TEST(test_boot_tags_corrupt_main_and_backup_zero_tags);
  RUN_TEST(test_boot_tags_leftover_tmp_removed_and_ignored);
  RUN_TEST(test_boot_tags_save_over_corrupt_main_keeps_good_backup);
  RUN_TEST(test_save_system_no_memory_for_current_file_keeps_it);
  RUN_TEST(test_commit_tags_no_memory_for_current_file_keeps_it);
  RUN_TEST(test_system_no_memory_power_cut_matrix_loads_old);
  RUN_TEST(test_boot_main_no_memory_uses_backup_and_save_keeps_main);
  RUN_TEST(test_save_system_no_memory_validating_new_file);
  RUN_TEST(test_commit_tags_no_memory_validating_new_file);
  RUN_TEST(test_save_system_no_memory_reading_tmp);
  RUN_TEST(test_save_system_no_memory_reading_main);
  RUN_TEST(test_boot_main_read_no_memory_uses_backup);
  RUN_TEST(test_commit_tags_replaces_main_with_overlong_string);
  RUN_TEST(test_commit_tags_rejects_upload_with_overlong_string);
  RUN_TEST(test_boot_tags_overlong_main_uses_backup_without_memory_flag);
  RUN_TEST(test_save_system_rejects_missing_wifi_ssid);
  RUN_TEST(test_save_system_rejects_empty_wifi_ssid);
  RUN_TEST(test_boot_system_empty_wifi_ssid_kept_with_fault);
  RUN_TEST(test_boot_system_short_wifi_password_kept_with_fault);
  RUN_TEST(test_boot_system_valid_wifi_unchanged_without_faults);
  RUN_TEST(test_save_system_accepts_open_network);
  RUN_TEST(test_save_system_accepts_64_char_hex_psk);
  RUN_TEST(test_save_system_rejects_missing_mqtt_broker);
  RUN_TEST(test_save_system_rejects_empty_mqtt_broker);
  RUN_TEST(test_save_system_rejects_missing_mqtt_port);
  RUN_TEST(test_save_system_rejects_missing_portal_username);
  RUN_TEST(test_save_system_rejects_empty_portal_username);
  RUN_TEST(test_save_system_rejects_missing_portal_password);
  RUN_TEST(test_save_system_rejects_empty_portal_password);
  RUN_TEST(test_boot_system_empty_portal_password_uses_default_credentials);
  RUN_TEST(test_boot_system_backup_with_empty_portal_password_uses_default_credentials);
  RUN_TEST(test_boot_system_both_portal_fields_empty_one_fault);
  RUN_TEST(test_reject_text_system_wrong_type);
  RUN_TEST(test_reject_text_system_wrong_type_string);
  RUN_TEST(test_reject_text_system_wrong_type_bool);
  RUN_TEST(test_reject_text_system_out_of_range);
  RUN_TEST(test_reject_text_system_out_of_range_negative);
  RUN_TEST(test_reject_text_system_too_long);
  RUN_TEST(test_reject_text_system_unknown_value);
  RUN_TEST(test_reject_text_system_wifi_password_one_char);
  RUN_TEST(test_reject_text_system_wifi_password_seven_chars);
  RUN_TEST(test_reject_text_system_wifi_password_too_long);
  RUN_TEST(test_reject_text_system_wifi_reconnect_below_1000);
  RUN_TEST(test_reject_text_system_not_an_object);
  RUN_TEST(test_reject_text_system_bad_json);
  RUN_TEST(test_reject_text_system_root_not_object);
  RUN_TEST(test_reject_text_system_empty_and_too_large);
  RUN_TEST(test_reject_text_system_memory);
  RUN_TEST(test_reject_text_tag_skipped_with_id);
  RUN_TEST(test_reject_text_tag_skipped_without_id);
  RUN_TEST(test_reject_text_tag_unknown_source);
  RUN_TEST(test_reject_text_tag_unknown_topic_type);
  RUN_TEST(test_reject_text_tag_unknown_access);
  RUN_TEST(test_reject_text_tag_unknown_word_order);
  RUN_TEST(test_reject_text_tag_accept_retained_not_boolean);
  RUN_TEST(test_reject_text_tag_id_above_max);
  RUN_TEST(test_reject_text_tag_duplicate_topic);
  RUN_TEST(test_reject_text_tag_duplicate_topic_publish_and_subscribe);
  RUN_TEST(test_reject_text_tag_topic_too_long);
  RUN_TEST(test_reject_text_tag_topic_wildcard);
  RUN_TEST(test_commit_tags_topics_differing_in_case_accepted);
  RUN_TEST(test_reject_text_tags_bad_json);
  RUN_TEST(test_reject_text_tags_root_not_array);
  RUN_TEST(test_reject_text_tags_empty);
  RUN_TEST(test_reject_text_tags_too_large);
  RUN_TEST(test_reject_text_tags_string_too_big);
  RUN_TEST(test_reject_text_tags_more_than_65535);
  RUN_TEST(test_reject_text_tags_memory);
  RUN_TEST(test_serial_8n2_parses_at_boot);
  RUN_TEST(test_serial_8n2_accepted_by_save);
  RUN_TEST(test_serial_enum_values_are_stable);
  RUN_TEST(test_serial_unknown_value_fault_at_boot);
  RUN_TEST(test_serial_unknown_value_rejected_by_save);
  RUN_TEST(test_tags_power_cut_with_corrupt_main_loads_backup_or_new);
  RUN_TEST(test_power_cut_during_boot_gives_same_result_next_boot);
  RUN_TEST(test_upload_accept_without_start_is_invalid_state);
  RUN_TEST(test_upload_exact_limit_accepted);
  RUN_TEST(test_upload_over_limit_is_sticky_and_rejected);
  RUN_TEST(test_upload_huge_chunk_does_not_overflow);
  RUN_TEST(test_upload_short_write_is_sticky_and_fails);
  RUN_TEST(test_upload_abort_ends_upload);
  RUN_TEST(test_upload_finish_null_result_keeps_upload_open);
  RUN_TEST(test_upload_finish_does_not_call_fault_hook);
  RUN_TEST(test_lock_save_take_and_release);
  RUN_TEST(test_lock_bad_args);
  RUN_TEST(test_lock_upload_not_stale_is_busy);
  RUN_TEST(test_lock_stale_upload_taken_over_by_begin);
  RUN_TEST(test_lock_stale_upload_taken_over_by_save);
  RUN_TEST(test_lock_activity_keeps_upload_alive);
  RUN_TEST(test_lock_upload_in_call_is_never_reclaimed);
  RUN_TEST(test_lock_begin_call_is_never_reclaimed);
  RUN_TEST(test_lock_save_is_never_reclaimed);
  RUN_TEST(test_lock_stale_check_survives_millis_wraparound);
  RUN_TEST(test_lock_negative_age_is_not_stale);
  RUN_TEST(test_lock_very_old_upload_reclaimable_after_reanchor);
  RUN_TEST(test_lock_upload_ids_are_never_zero_or_reused_in_a_row);
  RUN_TEST(test_lock_ended_upload_frees_lock);
  RUN_TEST(test_parse_for_save_complete_file_has_no_faults);
  RUN_TEST(test_parse_for_boot_empty_object_has_no_faults);
  return UNITY_END();
}
