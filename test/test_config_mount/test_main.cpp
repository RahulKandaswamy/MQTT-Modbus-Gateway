// Host-side tests for the config filesystem mount policy (ISS-029): retry the
// mount once, then format explicitly and report it; never format silently.
// Run with:  pio test -e native -f test_config_mount

#include <string.h>
#include <unity.h>

#include "config_mount.h"
#include "config_parse.h"

/* ------------------------------------------------------------- fake ops
 * mountResults[i] is the result of the i-th mount() call (false past the
 * script). Each call is appended to `calls` ('m' mount, 'f' format) so the
 * order can be checked. */

#define MAX_SCRIPT 4

static bool mountResults[MAX_SCRIPT];
static bool formatResult;
static int mountCalls;
static int formatCalls;
static char calls[16];
static int hookCalls;

static void record(char c) {
  size_t n = strlen(calls);
  if (n + 1 < sizeof(calls)) {
    calls[n] = c;
    calls[n + 1] = '\0';
  }
}

static bool fake_mount(void) {
  bool r = mountCalls < MAX_SCRIPT ? mountResults[mountCalls] : false;
  mountCalls++;
  record('m');
  return r;
}

static bool fake_format(void) {
  formatCalls++;
  record('f');
  return formatResult;
}

static void count_hook(const char*) { hookCalls++; }

static const config_mount_ops_t kOps = {fake_mount, fake_format};
static config_status_t st;

static void script(bool m1, bool m2, bool fmt, bool m3) {
  mountResults[0] = m1;
  mountResults[1] = m2;
  mountResults[2] = m3;
  mountResults[3] = false;
  formatResult = fmt;
}

void setUp(void) {
  memset(mountResults, 0, sizeof(mountResults));
  formatResult = false;
  mountCalls = 0;
  formatCalls = 0;
  calls[0] = '\0';
  hookCalls = 0;
  config_status_reset(&st);
  config_set_fault_hook(count_hook);
}

void tearDown(void) { config_set_fault_hook(NULL); }

static void assert_fault(uint8_t index, const char* text) {
  TEST_ASSERT_TRUE_MESSAGE(index < st.faultCount, "fault index out of range");
  TEST_ASSERT_EQUAL_STRING(text, st.faults[index]);
  TEST_ASSERT_TRUE(config_fault_is_file_level(st.faults[index]));
}

/* ----------------------------------------------------------------- policy */

void test_mount_first_ok_no_format_no_fault(void) {
  script(true, false, false, false);
  TEST_ASSERT_EQUAL(CONFIG_MOUNT_OK, config_mount_fs(&kOps, &st));
  TEST_ASSERT_TRUE(st.fsMounted);
  TEST_ASSERT_FALSE(st.fsFormatted);
  TEST_ASSERT_EQUAL_INT(1, mountCalls);
  TEST_ASSERT_EQUAL_INT(0, formatCalls);
  TEST_ASSERT_EQUAL_UINT16(0, st.faultTotal);
  TEST_ASSERT_FALSE(config_has_faults(&st));
  TEST_ASSERT_EQUAL_INT(0, hookCalls);
}

void test_mount_retry_ok_no_format_no_fault(void) {
  script(false, true, false, false);
  TEST_ASSERT_EQUAL(CONFIG_MOUNT_OK_RETRIED, config_mount_fs(&kOps, &st));
  TEST_ASSERT_TRUE(st.fsMounted);
  TEST_ASSERT_FALSE(st.fsFormatted);
  TEST_ASSERT_EQUAL_INT(2, mountCalls);
  TEST_ASSERT_EQUAL_INT(0, formatCalls);
  TEST_ASSERT_EQUAL_STRING("mm", calls);
  TEST_ASSERT_EQUAL_UINT16(0, st.faultTotal);
  TEST_ASSERT_FALSE(config_has_faults(&st));
  TEST_ASSERT_EQUAL_INT(0, hookCalls);
}

void test_mount_both_fail_format_ok_mount_ok_reports_formatted(void) {
  script(false, false, true, true);
  TEST_ASSERT_EQUAL(CONFIG_MOUNT_FORMATTED, config_mount_fs(&kOps, &st));
  TEST_ASSERT_TRUE(st.fsMounted);
  TEST_ASSERT_TRUE(st.fsFormatted);
  TEST_ASSERT_EQUAL_INT(3, mountCalls);
  TEST_ASSERT_EQUAL_INT(1, formatCalls);
  TEST_ASSERT_EQUAL_STRING("mmfm", calls);
  TEST_ASSERT_EQUAL_UINT8(1, st.faultCount);
  TEST_ASSERT_EQUAL_UINT16(1, st.faultTotal);
  assert_fault(0, "LittleFS unreadable, formatted (config lost)");
  TEST_ASSERT_TRUE(config_has_faults(&st));
  TEST_ASSERT_EQUAL_INT(1, hookCalls);
}

void test_mount_format_fails_not_mounted_both_faults(void) {
  script(false, false, false, true);  // a later mount would succeed: must not be tried
  TEST_ASSERT_EQUAL(CONFIG_MOUNT_FORMAT_FAILED, config_mount_fs(&kOps, &st));
  TEST_ASSERT_FALSE(st.fsMounted);
  TEST_ASSERT_FALSE(st.fsFormatted);
  TEST_ASSERT_EQUAL_INT(2, mountCalls);
  TEST_ASSERT_EQUAL_INT(1, formatCalls);
  TEST_ASSERT_EQUAL_STRING("mmf", calls);
  TEST_ASSERT_EQUAL_UINT8(2, st.faultCount);
  TEST_ASSERT_EQUAL_UINT16(2, st.faultTotal);
  assert_fault(0, "LittleFS mount failed");
  assert_fault(1, "LittleFS format failed");
  TEST_ASSERT_TRUE(config_has_faults(&st));
  TEST_ASSERT_EQUAL_INT(2, hookCalls);
}

void test_mount_after_format_fails_not_mounted_fault(void) {
  script(false, false, true, false);
  TEST_ASSERT_EQUAL(CONFIG_MOUNT_FAILED, config_mount_fs(&kOps, &st));
  TEST_ASSERT_FALSE(st.fsMounted);
  TEST_ASSERT_TRUE(st.fsFormatted);  // the format ran: the data is gone
  TEST_ASSERT_EQUAL_INT(3, mountCalls);
  TEST_ASSERT_EQUAL_INT(1, formatCalls);
  TEST_ASSERT_EQUAL_STRING("mmfm", calls);
  TEST_ASSERT_EQUAL_UINT8(1, st.faultCount);
  TEST_ASSERT_EQUAL_UINT16(1, st.faultTotal);
  assert_fault(0, "LittleFS mount failed");
  TEST_ASSERT_TRUE(config_has_faults(&st));
}

void test_mount_keeps_other_status_fields(void) {
  config_status_add_fault(&st, "system: earlier");
  st.tagsLoaded = 5;
  script(false, false, true, true);
  config_mount_fs(&kOps, &st);
  TEST_ASSERT_EQUAL_UINT16(5, st.tagsLoaded);
  TEST_ASSERT_EQUAL_UINT8(2, st.faultCount);
  TEST_ASSERT_EQUAL_STRING("system: earlier", st.faults[0]);
  assert_fault(1, CONFIG_MOUNT_FAULT_FORMATTED);
}

void test_mount_formatted_fault_kept_when_list_full(void) {
  for (int i = 0; i < CONFIG_MAX_FAULTS; i++) config_status_add_fault(&st, "tag %d: x", i);
  script(false, false, true, true);
  config_mount_fs(&kOps, &st);
  TEST_ASSERT_EQUAL_UINT8(CONFIG_MAX_FAULTS, st.faultCount);
  assert_fault(CONFIG_MAX_FAULTS - 1, CONFIG_MOUNT_FAULT_FORMATTED);
}

/* ------------------------------------------------------------ bad arguments */

void test_mount_null_ops_no_calls_fault(void) {
  TEST_ASSERT_EQUAL(CONFIG_MOUNT_FAILED, config_mount_fs(NULL, &st));
  TEST_ASSERT_FALSE(st.fsMounted);
  TEST_ASSERT_FALSE(st.fsFormatted);
  assert_fault(0, "LittleFS mount failed");
}

void test_mount_null_functions_no_calls(void) {
  const config_mount_ops_t noFormat = {fake_mount, NULL};
  const config_mount_ops_t noMount = {NULL, fake_format};
  TEST_ASSERT_EQUAL(CONFIG_MOUNT_FAILED, config_mount_fs(&noFormat, &st));
  TEST_ASSERT_EQUAL(CONFIG_MOUNT_FAILED, config_mount_fs(&noMount, &st));
  TEST_ASSERT_EQUAL_INT(0, mountCalls);
  TEST_ASSERT_EQUAL_INT(0, formatCalls);
  TEST_ASSERT_FALSE(st.fsMounted);
}

void test_mount_null_status_no_calls(void) {
  script(true, true, true, true);
  TEST_ASSERT_EQUAL(CONFIG_MOUNT_FAILED, config_mount_fs(&kOps, NULL));
  TEST_ASSERT_EQUAL_INT(0, mountCalls);
  TEST_ASSERT_EQUAL_INT(0, formatCalls);
}

/* ------------------------------------------------------------ status flags */

void test_status_reset_clears_fs_formatted(void) {
  st.fsFormatted = true;
  config_status_reset(&st);
  TEST_ASSERT_FALSE(st.fsFormatted);
}

void test_has_faults_when_fs_formatted(void) {
  TEST_ASSERT_FALSE(config_has_faults(&st));
  st.fsFormatted = true;  // even without a recorded fault
  TEST_ASSERT_TRUE(config_has_faults(&st));
}

void test_fault_texts_fit_and_are_file_level(void) {
  const char* texts[] = {CONFIG_MOUNT_FAULT_FORMATTED, CONFIG_MOUNT_FAULT_MOUNT,
                         CONFIG_MOUNT_FAULT_FORMAT};
  for (size_t i = 0; i < sizeof(texts) / sizeof(texts[0]); i++) {
    TEST_ASSERT_TRUE(strlen(texts[i]) < CONFIG_FAULT_MSG_LEN);
    TEST_ASSERT_TRUE(config_fault_is_file_level(texts[i]));
  }
  TEST_ASSERT_EQUAL_STRING("LittleFS unreadable, formatted (config lost)",
                           CONFIG_MOUNT_FAULT_FORMATTED);
  TEST_ASSERT_EQUAL_STRING("LittleFS mount failed", CONFIG_MOUNT_FAULT_MOUNT);
  TEST_ASSERT_EQUAL_STRING("LittleFS format failed", CONFIG_MOUNT_FAULT_FORMAT);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_mount_first_ok_no_format_no_fault);
  RUN_TEST(test_mount_retry_ok_no_format_no_fault);
  RUN_TEST(test_mount_both_fail_format_ok_mount_ok_reports_formatted);
  RUN_TEST(test_mount_format_fails_not_mounted_both_faults);
  RUN_TEST(test_mount_after_format_fails_not_mounted_fault);
  RUN_TEST(test_mount_keeps_other_status_fields);
  RUN_TEST(test_mount_formatted_fault_kept_when_list_full);
  RUN_TEST(test_mount_null_ops_no_calls_fault);
  RUN_TEST(test_mount_null_functions_no_calls);
  RUN_TEST(test_mount_null_status_no_calls);
  RUN_TEST(test_status_reset_clears_fs_formatted);
  RUN_TEST(test_has_faults_when_fs_formatted);
  RUN_TEST(test_fault_texts_fit_and_are_file_level);
  return UNITY_END();
}
