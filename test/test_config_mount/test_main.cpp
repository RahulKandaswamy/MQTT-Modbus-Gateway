// Host-side tests for the config filesystem mount policy (ISS-029): retry the
// mount once after a pause, format only a corrupt partition, tell a blank
// partition (first boot) from a corrupt one, never format silently.
// Run with:  pio test -e native -f test_config_mount

#include <stdio.h>
#include <string.h>
#include <unity.h>

#include "config_mount.h"
#include "config_parse.h"

/* ------------------------------------------------------------- fake ops
 * mountResults[i] is the result of the i-th mount() call (OTHER past the
 * script). Every call is appended to `calls` so the order can be checked:
 * 'm' mount, 'f' format, 'b' is_blank, 'd' delay_ms. */

#define MAX_SCRIPT 4

static config_mount_io_t mountResults[MAX_SCRIPT];
static const char* mountErrName;  // written for OTHER results
static bool formatResult;
static bool blankResult;
static int mountCalls;
static int formatCalls;
static int blankCalls;
static int delayCalls;
static uint32_t lastDelayMs;
static char calls[16];
static int hookCalls;

static void record(char c) {
  size_t n = strlen(calls);
  if (n + 1 < sizeof(calls)) {
    calls[n] = c;
    calls[n + 1] = '\0';
  }
}

static config_mount_io_t fake_mount(char* errName, size_t errNameLen) {
  config_mount_io_t r = mountCalls < MAX_SCRIPT ? mountResults[mountCalls] : CONFIG_MOUNT_IO_OTHER;
  mountCalls++;
  record('m');
  TEST_ASSERT_NOT_NULL(errName);
  TEST_ASSERT_EQUAL_size_t(CONFIG_MOUNT_ERR_NAME_LEN, errNameLen);
  if (r == CONFIG_MOUNT_IO_OTHER && mountErrName != NULL) {
    snprintf(errName, errNameLen, "%s", mountErrName);
  }
  return r;
}

static bool fake_format(void) {
  formatCalls++;
  record('f');
  return formatResult;
}

static bool fake_is_blank(void) {
  blankCalls++;
  record('b');
  return blankResult;
}

static void fake_delay(uint32_t ms) {
  delayCalls++;
  lastDelayMs = ms;
  record('d');
}

static void count_hook(const char*) { hookCalls++; }

static const config_mount_ops_t kOps = {fake_mount, fake_format, fake_is_blank, fake_delay};
static config_status_t st;

static const config_mount_io_t OK = CONFIG_MOUNT_IO_OK;
static const config_mount_io_t CORRUPT = CONFIG_MOUNT_IO_CORRUPT;
static const config_mount_io_t OTHER = CONFIG_MOUNT_IO_OTHER;

static void script(config_mount_io_t m1, config_mount_io_t m2, bool blank, bool fmt,
                   config_mount_io_t m3) {
  mountResults[0] = m1;
  mountResults[1] = m2;
  mountResults[2] = m3;
  mountResults[3] = OTHER;
  blankResult = blank;
  formatResult = fmt;
}

void setUp(void) {
  for (int i = 0; i < MAX_SCRIPT; i++) mountResults[i] = OTHER;
  mountErrName = NULL;
  formatResult = false;
  blankResult = false;
  mountCalls = formatCalls = blankCalls = delayCalls = 0;
  lastDelayMs = 0;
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

/* ------------------------------------------------------- mount without format */

void test_mount_first_ok_no_format_no_fault(void) {
  script(OK, CORRUPT, false, true, OK);
  TEST_ASSERT_EQUAL(CONFIG_MOUNT_OK, config_mount_fs(&kOps, &st));
  TEST_ASSERT_TRUE(st.fsMounted);
  TEST_ASSERT_FALSE(st.fsFormatted);
  TEST_ASSERT_EQUAL_STRING("m", calls);  // no delay, no blank check, no format
  TEST_ASSERT_EQUAL_UINT16(0, st.faultTotal);
  TEST_ASSERT_FALSE(config_has_faults(&st));
  TEST_ASSERT_EQUAL_INT(0, hookCalls);
}

void test_mount_retry_after_delay_ok_no_format_no_fault(void) {
  script(CORRUPT, OK, false, true, OK);
  TEST_ASSERT_EQUAL(CONFIG_MOUNT_OK_RETRIED, config_mount_fs(&kOps, &st));
  TEST_ASSERT_TRUE(st.fsMounted);
  TEST_ASSERT_FALSE(st.fsFormatted);
  TEST_ASSERT_EQUAL_STRING("mdm", calls);  // one delay, before the retry
  TEST_ASSERT_EQUAL_INT(1, delayCalls);
  TEST_ASSERT_EQUAL_UINT32(CONFIG_MOUNT_RETRY_DELAY_MS, lastDelayMs);
  TEST_ASSERT_EQUAL_UINT32(100, lastDelayMs);
  TEST_ASSERT_EQUAL_INT(0, formatCalls);
  TEST_ASSERT_EQUAL_UINT16(0, st.faultTotal);
  TEST_ASSERT_FALSE(config_has_faults(&st));
}

void test_mount_retry_ok_after_other_failure(void) {
  script(OTHER, OK, false, true, OK);
  TEST_ASSERT_EQUAL(CONFIG_MOUNT_OK_RETRIED, config_mount_fs(&kOps, &st));
  TEST_ASSERT_TRUE(st.fsMounted);
  TEST_ASSERT_EQUAL_STRING("mdm", calls);
  TEST_ASSERT_EQUAL_UINT16(0, st.faultTotal);
}

/* --------------------------------------------- non-corrupt failure: no format */

void test_mount_other_failure_never_formats(void) {
  mountErrName = "ESP_ERR_NO_MEM";
  script(OTHER, OTHER, false, true, OK);
  TEST_ASSERT_EQUAL(CONFIG_MOUNT_FAILED, config_mount_fs(&kOps, &st));
  TEST_ASSERT_FALSE(st.fsMounted);
  TEST_ASSERT_FALSE(st.fsFormatted);
  TEST_ASSERT_EQUAL_STRING("mdm", calls);  // no blank check, no format
  TEST_ASSERT_EQUAL_UINT8(1, st.faultCount);
  assert_fault(0, "LittleFS mount failed (ESP_ERR_NO_MEM)");
  TEST_ASSERT_TRUE(config_has_faults(&st));
  TEST_ASSERT_EQUAL_INT(1, hookCalls);
}

void test_mount_corrupt_then_other_never_formats(void) {
  // The retry's result decides: OTHER means the data may still be fine.
  mountErrName = "ESP_ERR_NOT_FOUND";
  script(CORRUPT, OTHER, false, true, OK);
  TEST_ASSERT_EQUAL(CONFIG_MOUNT_FAILED, config_mount_fs(&kOps, &st));
  TEST_ASSERT_EQUAL_INT(0, formatCalls);
  TEST_ASSERT_EQUAL_INT(0, blankCalls);
  assert_fault(0, "LittleFS mount failed (ESP_ERR_NOT_FOUND)");
}

void test_mount_other_without_name_plain_fault(void) {
  script(OTHER, OTHER, false, true, OK);
  TEST_ASSERT_EQUAL(CONFIG_MOUNT_FAILED, config_mount_fs(&kOps, &st));
  assert_fault(0, "LittleFS mount failed");
}

void test_mount_other_long_name_fits(void) {
  mountErrName = "ESP_ERR_A_VERY_LONG_ERROR_NAME_THAT_DOES_NOT_FIT_ANYWHERE_AT_ALL";
  script(OTHER, OTHER, false, true, OK);
  config_mount_fs(&kOps, &st);
  TEST_ASSERT_EQUAL_UINT8(1, st.faultCount);
  TEST_ASSERT_TRUE(strlen(st.faults[0]) < CONFIG_FAULT_MSG_LEN);
  TEST_ASSERT_EQUAL_STRING("LittleFS mount failed (ESP_ERR_A_VERY_LONG_ERROR_NAME_)",
                           st.faults[0]);
  TEST_ASSERT_TRUE(config_fault_is_file_level(st.faults[0]));
}

/* -------------------------------------------------------- corrupt: format */

void test_mount_corrupt_not_blank_formatted_config_lost(void) {
  script(CORRUPT, CORRUPT, false, true, OK);
  TEST_ASSERT_EQUAL(CONFIG_MOUNT_FORMATTED, config_mount_fs(&kOps, &st));
  TEST_ASSERT_TRUE(st.fsMounted);
  TEST_ASSERT_TRUE(st.fsFormatted);
  TEST_ASSERT_EQUAL_STRING("mdmbfm", calls);  // blank check before the format
  TEST_ASSERT_EQUAL_INT(1, formatCalls);
  TEST_ASSERT_EQUAL_INT(1, delayCalls);
  TEST_ASSERT_EQUAL_UINT8(1, st.faultCount);
  TEST_ASSERT_EQUAL_UINT16(1, st.faultTotal);
  assert_fault(0, "LittleFS unreadable, formatted (config lost)");
  TEST_ASSERT_TRUE(config_has_faults(&st));
  TEST_ASSERT_EQUAL_INT(1, hookCalls);
}

void test_mount_other_then_corrupt_formats(void) {
  script(OTHER, CORRUPT, false, true, OK);
  TEST_ASSERT_EQUAL(CONFIG_MOUNT_FORMATTED, config_mount_fs(&kOps, &st));
  TEST_ASSERT_EQUAL_STRING("mdmbfm", calls);
  TEST_ASSERT_TRUE(st.fsFormatted);
}

void test_mount_blank_formatted_first_boot_nothing_lost(void) {
  script(CORRUPT, CORRUPT, true, true, OK);
  TEST_ASSERT_EQUAL(CONFIG_MOUNT_FORMATTED_BLANK, config_mount_fs(&kOps, &st));
  TEST_ASSERT_TRUE(st.fsMounted);
  TEST_ASSERT_FALSE(st.fsFormatted);  // nothing was lost
  TEST_ASSERT_EQUAL_STRING("mdmbfm", calls);
  TEST_ASSERT_EQUAL_UINT8(1, st.faultCount);
  assert_fault(0, "LittleFS empty, formatted (first boot)");
  TEST_ASSERT_TRUE(config_has_faults(&st));  // still reported
}

void test_mount_format_fails_not_mounted_both_faults(void) {
  script(CORRUPT, CORRUPT, false, false, OK);  // a later mount would succeed: not tried
  TEST_ASSERT_EQUAL(CONFIG_MOUNT_FORMAT_FAILED, config_mount_fs(&kOps, &st));
  TEST_ASSERT_FALSE(st.fsMounted);
  TEST_ASSERT_FALSE(st.fsFormatted);
  TEST_ASSERT_EQUAL_STRING("mdmbf", calls);
  TEST_ASSERT_EQUAL_UINT8(2, st.faultCount);
  TEST_ASSERT_EQUAL_UINT16(2, st.faultTotal);
  assert_fault(0, "LittleFS mount failed");
  assert_fault(1, "LittleFS format failed");
  TEST_ASSERT_EQUAL_INT(2, hookCalls);
}

void test_mount_after_format_fails_not_mounted_two_faults(void) {
  script(CORRUPT, CORRUPT, false, true, CORRUPT);
  TEST_ASSERT_EQUAL(CONFIG_MOUNT_FAILED_AFTER_FORMAT, config_mount_fs(&kOps, &st));
  TEST_ASSERT_FALSE(st.fsMounted);
  TEST_ASSERT_TRUE(st.fsFormatted);  // the format ran: the data is gone
  TEST_ASSERT_EQUAL_STRING("mdmbfm", calls);
  TEST_ASSERT_EQUAL_UINT8(2, st.faultCount);
  assert_fault(0, "LittleFS mount failed");
  assert_fault(1, "LittleFS formatted, mount still failed");
  TEST_ASSERT_TRUE(config_has_faults(&st));
}

void test_mount_after_format_fails_other_names_error(void) {
  mountErrName = "ESP_ERR_NO_MEM";
  script(CORRUPT, CORRUPT, false, true, OTHER);
  TEST_ASSERT_EQUAL(CONFIG_MOUNT_FAILED_AFTER_FORMAT, config_mount_fs(&kOps, &st));
  assert_fault(0, "LittleFS mount failed (ESP_ERR_NO_MEM)");
  assert_fault(1, "LittleFS formatted, mount still failed");
}

void test_mount_after_format_of_blank_fails_nothing_lost(void) {
  script(CORRUPT, CORRUPT, true, true, CORRUPT);
  TEST_ASSERT_EQUAL(CONFIG_MOUNT_FAILED_AFTER_FORMAT, config_mount_fs(&kOps, &st));
  TEST_ASSERT_FALSE(st.fsMounted);
  TEST_ASSERT_FALSE(st.fsFormatted);
  assert_fault(1, "LittleFS formatted, mount still failed");
}

/* ------------------------------------------------------------ status fields */

void test_mount_keeps_other_status_fields(void) {
  config_status_add_fault(&st, "system: earlier");
  st.tagsLoaded = 5;
  script(CORRUPT, CORRUPT, false, true, OK);
  config_mount_fs(&kOps, &st);
  TEST_ASSERT_EQUAL_UINT16(5, st.tagsLoaded);
  TEST_ASSERT_EQUAL_UINT8(2, st.faultCount);
  TEST_ASSERT_EQUAL_STRING("system: earlier", st.faults[0]);
  assert_fault(1, CONFIG_MOUNT_FAULT_FORMATTED);
}

void test_mount_formatted_fault_kept_when_list_full(void) {
  for (int i = 0; i < CONFIG_MAX_FAULTS; i++) config_status_add_fault(&st, "tag %d: x", i);
  script(CORRUPT, CORRUPT, false, true, OK);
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
  const config_mount_ops_t partial[] = {
      {NULL, fake_format, fake_is_blank, fake_delay},
      {fake_mount, NULL, fake_is_blank, fake_delay},
      {fake_mount, fake_format, NULL, fake_delay},
      {fake_mount, fake_format, fake_is_blank, NULL},
  };
  for (size_t i = 0; i < sizeof(partial) / sizeof(partial[0]); i++) {
    TEST_ASSERT_EQUAL(CONFIG_MOUNT_FAILED, config_mount_fs(&partial[i], &st));
  }
  TEST_ASSERT_EQUAL_STRING("", calls);
  TEST_ASSERT_FALSE(st.fsMounted);
}

void test_mount_null_status_no_calls(void) {
  script(OK, OK, false, true, OK);
  TEST_ASSERT_EQUAL(CONFIG_MOUNT_FAILED, config_mount_fs(&kOps, NULL));
  TEST_ASSERT_EQUAL_STRING("", calls);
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
  const char* texts[] = {CONFIG_MOUNT_FAULT_FORMATTED, CONFIG_MOUNT_FAULT_FORMATTED_BLANK,
                         CONFIG_MOUNT_FAULT_MOUNT, CONFIG_MOUNT_FAULT_FORMAT,
                         CONFIG_MOUNT_FAULT_MOUNT_AFTER_FORMAT};
  for (size_t i = 0; i < sizeof(texts) / sizeof(texts[0]); i++) {
    TEST_ASSERT_TRUE(strlen(texts[i]) < CONFIG_FAULT_MSG_LEN);
    TEST_ASSERT_TRUE(config_fault_is_file_level(texts[i]));
  }
  // "LittleFS mount failed (" + longest stored name + ")" fits too.
  TEST_ASSERT_TRUE(strlen(CONFIG_MOUNT_FAULT_MOUNT) + 3 + (CONFIG_MOUNT_ERR_NAME_LEN - 1) <
                   CONFIG_FAULT_MSG_LEN);
  TEST_ASSERT_EQUAL_STRING("LittleFS unreadable, formatted (config lost)",
                           CONFIG_MOUNT_FAULT_FORMATTED);
  TEST_ASSERT_EQUAL_STRING("LittleFS empty, formatted (first boot)",
                           CONFIG_MOUNT_FAULT_FORMATTED_BLANK);
  TEST_ASSERT_EQUAL_STRING("LittleFS mount failed", CONFIG_MOUNT_FAULT_MOUNT);
  TEST_ASSERT_EQUAL_STRING("LittleFS format failed", CONFIG_MOUNT_FAULT_FORMAT);
  TEST_ASSERT_EQUAL_STRING("LittleFS formatted, mount still failed",
                           CONFIG_MOUNT_FAULT_MOUNT_AFTER_FORMAT);
}

/* ------------------------------------------------------------ blank check */

void test_all_erased(void) {
  uint8_t buf[300];
  memset(buf, 0xFF, sizeof(buf));
  TEST_ASSERT_TRUE(config_mount_all_erased(buf, sizeof(buf)));
  TEST_ASSERT_TRUE(config_mount_all_erased(buf, 1));
  buf[299] = 0xFE;  // last byte programmed
  TEST_ASSERT_FALSE(config_mount_all_erased(buf, sizeof(buf)));
  TEST_ASSERT_TRUE(config_mount_all_erased(buf, 299));
  buf[0] = 0x00;
  TEST_ASSERT_FALSE(config_mount_all_erased(buf, 1));
  TEST_ASSERT_FALSE(config_mount_all_erased(buf, 0));
  TEST_ASSERT_FALSE(config_mount_all_erased(NULL, 10));
  TEST_ASSERT_EQUAL_UINT32(8192, CONFIG_MOUNT_BLANK_CHECK_BYTES);
}

/* ------------------------------------- defaults boot: never format (ADR 0022) */

void test_no_format_first_ok(void) {
  script(OK, CORRUPT, false, true, OK);
  TEST_ASSERT_EQUAL(CONFIG_MOUNT_OK, config_mount_fs_no_format(&kOps, &st));
  TEST_ASSERT_TRUE(st.fsMounted);
  TEST_ASSERT_EQUAL_STRING("m", calls);
  TEST_ASSERT_EQUAL_UINT16(0, st.faultTotal);
}

void test_no_format_retry_ok(void) {
  script(CORRUPT, OK, false, true, OK);
  TEST_ASSERT_EQUAL(CONFIG_MOUNT_OK_RETRIED, config_mount_fs_no_format(&kOps, &st));
  TEST_ASSERT_TRUE(st.fsMounted);
  TEST_ASSERT_EQUAL_STRING("mdm", calls);
  TEST_ASSERT_EQUAL_UINT32(CONFIG_MOUNT_RETRY_DELAY_MS, lastDelayMs);
  TEST_ASSERT_EQUAL_UINT16(0, st.faultTotal);
}

void test_no_format_corrupt_left_untouched(void) {
  // Where config_mount_fs would format (corrupt, not blank: config lost).
  script(CORRUPT, CORRUPT, false, true, OK);
  TEST_ASSERT_EQUAL(CONFIG_MOUNT_FAILED, config_mount_fs_no_format(&kOps, &st));
  TEST_ASSERT_FALSE(st.fsMounted);
  TEST_ASSERT_FALSE(st.fsFormatted);
  TEST_ASSERT_EQUAL_STRING("mdm", calls);  // no blank check, no format, no 3rd mount
  TEST_ASSERT_EQUAL_INT(0, formatCalls);
  TEST_ASSERT_EQUAL_INT(0, blankCalls);
  TEST_ASSERT_EQUAL_UINT8(1, st.faultCount);
  assert_fault(0, "LittleFS unreadable, not formatted");
  TEST_ASSERT_EQUAL_INT(1, hookCalls);
}

void test_no_format_blank_left_untouched(void) {
  script(CORRUPT, CORRUPT, true, true, OK);
  TEST_ASSERT_EQUAL(CONFIG_MOUNT_FAILED, config_mount_fs_no_format(&kOps, &st));
  TEST_ASSERT_EQUAL_INT(0, formatCalls);
  TEST_ASSERT_FALSE(st.fsMounted);
  assert_fault(0, CONFIG_MOUNT_FAULT_NOT_FORMATTED);
}

void test_no_format_other_failure_names_error(void) {
  mountErrName = "ESP_ERR_NO_MEM";
  script(OTHER, OTHER, false, true, OK);
  TEST_ASSERT_EQUAL(CONFIG_MOUNT_FAILED, config_mount_fs_no_format(&kOps, &st));
  TEST_ASSERT_EQUAL_STRING("mdm", calls);
  assert_fault(0, "LittleFS mount failed (ESP_ERR_NO_MEM)");
}

void test_no_format_works_without_format_ops(void) {
  const config_mount_ops_t mountOnly = {fake_mount, NULL, NULL, fake_delay};
  script(CORRUPT, OK, false, true, OK);
  TEST_ASSERT_EQUAL(CONFIG_MOUNT_OK_RETRIED, config_mount_fs_no_format(&mountOnly, &st));
  TEST_ASSERT_TRUE(st.fsMounted);
}

void test_no_format_bad_args(void) {
  TEST_ASSERT_EQUAL(CONFIG_MOUNT_FAILED, config_mount_fs_no_format(&kOps, NULL));
  TEST_ASSERT_EQUAL(CONFIG_MOUNT_FAILED, config_mount_fs_no_format(NULL, &st));
  assert_fault(0, "LittleFS mount failed");
  const config_mount_ops_t noMount = {NULL, fake_format, fake_is_blank, fake_delay};
  const config_mount_ops_t noDelay = {fake_mount, fake_format, fake_is_blank, NULL};
  TEST_ASSERT_EQUAL(CONFIG_MOUNT_FAILED, config_mount_fs_no_format(&noMount, &st));
  TEST_ASSERT_EQUAL(CONFIG_MOUNT_FAILED, config_mount_fs_no_format(&noDelay, &st));
  TEST_ASSERT_EQUAL_STRING("", calls);
  TEST_ASSERT_FALSE(st.fsMounted);
}

void test_no_format_fault_text_fits_and_is_file_level(void) {
  TEST_ASSERT_EQUAL_STRING("LittleFS unreadable, not formatted", CONFIG_MOUNT_FAULT_NOT_FORMATTED);
  TEST_ASSERT_TRUE(strlen(CONFIG_MOUNT_FAULT_NOT_FORMATTED) < CONFIG_FAULT_MSG_LEN);
  TEST_ASSERT_TRUE(config_fault_is_file_level(CONFIG_MOUNT_FAULT_NOT_FORMATTED));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_no_format_first_ok);
  RUN_TEST(test_no_format_retry_ok);
  RUN_TEST(test_no_format_corrupt_left_untouched);
  RUN_TEST(test_no_format_blank_left_untouched);
  RUN_TEST(test_no_format_other_failure_names_error);
  RUN_TEST(test_no_format_works_without_format_ops);
  RUN_TEST(test_no_format_bad_args);
  RUN_TEST(test_no_format_fault_text_fits_and_is_file_level);
  RUN_TEST(test_all_erased);
  RUN_TEST(test_mount_first_ok_no_format_no_fault);
  RUN_TEST(test_mount_retry_after_delay_ok_no_format_no_fault);
  RUN_TEST(test_mount_retry_ok_after_other_failure);
  RUN_TEST(test_mount_other_failure_never_formats);
  RUN_TEST(test_mount_corrupt_then_other_never_formats);
  RUN_TEST(test_mount_other_without_name_plain_fault);
  RUN_TEST(test_mount_other_long_name_fits);
  RUN_TEST(test_mount_corrupt_not_blank_formatted_config_lost);
  RUN_TEST(test_mount_other_then_corrupt_formats);
  RUN_TEST(test_mount_blank_formatted_first_boot_nothing_lost);
  RUN_TEST(test_mount_format_fails_not_mounted_both_faults);
  RUN_TEST(test_mount_after_format_fails_not_mounted_two_faults);
  RUN_TEST(test_mount_after_format_fails_other_names_error);
  RUN_TEST(test_mount_after_format_of_blank_fails_nothing_lost);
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
