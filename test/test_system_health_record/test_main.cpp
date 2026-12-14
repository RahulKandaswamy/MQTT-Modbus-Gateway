// Host-side unit tests for the boot record and safe-mode decision
// (system_health_record, ISS-005).
// Run with:  pio test -e native -f test_system_health_record

#include <stdio.h>
#include <string.h>
#include <unity.h>

#include "system_health_record.h"

static system_health_record_t gRec;
static system_health_decision_t gDec;

void setUp(void) {
  memset(&gRec, 0, sizeof(gRec));
  memset(&gDec, 0, sizeof(gDec));
}
void tearDown(void) {}

static system_health_note_info_t note_of(system_restart_cause_t cause, const char* detail,
                                         uint32_t uptimeSec) {
  system_health_note_t raw;
  system_health_note_make(&raw, cause, detail, uptimeSec);
  system_health_note_info_t info;
  system_health_note_read(&raw, &info);
  return info;
}

// One boot with the given reset and note (cause NONE + no detail = no note).
static void boot(system_reset_reason_t reason, system_restart_cause_t cause, const char* detail) {
  if (cause == SYSTEM_RESTART_NONE && detail == NULL) {
    system_health_on_boot(&gRec, reason, NULL, &gRec, &gDec);
    return;
  }
  system_health_note_info_t n = note_of(cause, detail, 42);
  system_health_on_boot(&gRec, reason, &n, &gRec, &gDec);
}

static void crash(void) { boot(SYSTEM_RESET_PANIC, SYSTEM_RESTART_NONE, NULL); }

// ------------------------------------------------------------ CRC and names

void test_crc32_check_value(void) {
  TEST_ASSERT_EQUAL_HEX32(0xCBF43926u, system_health_crc32("123456789", 9));
  TEST_ASSERT_EQUAL_HEX32(0x00000000u, system_health_crc32(NULL, 5));
  TEST_ASSERT_EQUAL_HEX32(0x00000000u, system_health_crc32("x", 0));
}

void test_reset_reason_names(void) {
  const char* expected[] = {"unknown", "power_on", "external", "software", "panic", "int_wdt",
                            "task_wdt", "wdt", "deep_sleep", "brownout", "sdio"};
  TEST_ASSERT_EQUAL(SYSTEM_RESET_REASON_COUNT, sizeof(expected) / sizeof(expected[0]));
  for (int i = 0; i < SYSTEM_RESET_REASON_COUNT; i++) {
    TEST_ASSERT_EQUAL_STRING(expected[i], system_reset_reason_name((system_reset_reason_t)i));
  }
  TEST_ASSERT_EQUAL_STRING("unknown", system_reset_reason_name(SYSTEM_RESET_REASON_COUNT));
  TEST_ASSERT_EQUAL_STRING("unknown", system_reset_reason_name((system_reset_reason_t)200));
}

void test_restart_cause_names(void) {
  const char* expected[] = {"none", "planned", "safe_mode_retry", "user_normal_boot",
                            "health_watchdog", "boot_oom"};
  TEST_ASSERT_EQUAL(SYSTEM_RESTART_CAUSE_COUNT, sizeof(expected) / sizeof(expected[0]));
  for (int i = 0; i < SYSTEM_RESTART_CAUSE_COUNT; i++) {
    TEST_ASSERT_EQUAL_STRING(expected[i], system_restart_cause_name((system_restart_cause_t)i));
  }
  TEST_ASSERT_EQUAL_STRING("unknown", system_restart_cause_name((system_restart_cause_t)99));
}

void test_class_and_source_names(void) {
  TEST_ASSERT_EQUAL_STRING("other", system_reset_class_name(SYSTEM_RESET_CLASS_OTHER));
  TEST_ASSERT_EQUAL_STRING("crash", system_reset_class_name(SYSTEM_RESET_CLASS_CRASH));
  TEST_ASSERT_EQUAL_STRING("planned", system_reset_class_name(SYSTEM_RESET_CLASS_PLANNED));
  TEST_ASSERT_EQUAL_STRING("power", system_reset_class_name(SYSTEM_RESET_CLASS_POWER));
  TEST_ASSERT_EQUAL_STRING("brownout", system_reset_class_name(SYSTEM_RESET_CLASS_BROWNOUT));
  TEST_ASSERT_EQUAL_STRING("unknown", system_reset_class_name(SYSTEM_RESET_CLASS_COUNT));
  TEST_ASSERT_EQUAL_STRING("fresh", system_health_source_name(SYSTEM_HEALTH_SRC_FRESH));
  TEST_ASSERT_EQUAL_STRING("nvs", system_health_source_name(SYSTEM_HEALTH_SRC_NVS));
  TEST_ASSERT_EQUAL_STRING("rtc", system_health_source_name(SYSTEM_HEALTH_SRC_RTC));
  TEST_ASSERT_EQUAL_STRING("unknown", system_health_source_name((system_health_source_t)9));
}

// ------------------------------------------------------------ note

void test_note_roundtrip(void) {
  system_health_note_info_t n = note_of(SYSTEM_RESTART_HEALTH_WATCHDOG, "acquisition", 1234);
  TEST_ASSERT_TRUE(n.valid);
  TEST_ASSERT_EQUAL(SYSTEM_RESTART_HEALTH_WATCHDOG, n.cause);
  TEST_ASSERT_EQUAL_UINT32(1234, n.uptimeSec);
  TEST_ASSERT_EQUAL_STRING("acquisition", n.detail);
}

void test_note_null_detail_is_empty(void) {
  system_health_note_info_t n = note_of(SYSTEM_RESTART_PLANNED, NULL, 7);
  TEST_ASSERT_TRUE(n.valid);
  TEST_ASSERT_EQUAL_STRING("", n.detail);
}

void test_note_long_detail_truncated(void) {
  system_health_note_info_t n = note_of(SYSTEM_RESTART_BOOT_OOM, "event handler register and more", 0);
  TEST_ASSERT_TRUE(n.valid);
  TEST_ASSERT_EQUAL(SYSTEM_HEALTH_DETAIL_LEN - 1, strlen(n.detail));
  TEST_ASSERT_EQUAL_MEMORY("event handler register and more", n.detail, SYSTEM_HEALTH_DETAIL_LEN - 1);
}

void test_note_non_printable_detail_replaced(void) {
  system_health_note_info_t n = note_of(SYSTEM_RESTART_HEALTH_WATCHDOG, "a\x01\"b\xff", 0);
  TEST_ASSERT_TRUE(n.valid);
  TEST_ASSERT_EQUAL_STRING("a?\"b?", n.detail);
}

void test_note_cause_out_of_range_stored_as_none(void) {
  system_health_note_info_t n = note_of((system_restart_cause_t)77, "x", 1);
  TEST_ASSERT_TRUE(n.valid);
  TEST_ASSERT_EQUAL(SYSTEM_RESTART_NONE, n.cause);
}

static void assert_note_invalid(const system_health_note_t* raw) {
  system_health_note_info_t n;
  memset(&n, 0xA5, sizeof(n));
  system_health_note_read(raw, &n);
  TEST_ASSERT_FALSE(n.valid);
  TEST_ASSERT_EQUAL(SYSTEM_RESTART_NONE, n.cause);
  TEST_ASSERT_EQUAL_UINT32(0, n.uptimeSec);
  TEST_ASSERT_EQUAL_STRING("", n.detail);
}

void test_note_garbage_reads_as_no_note(void) {
  system_health_note_t raw;
  uint32_t seed = 12345u;
  for (int round = 0; round < 200; round++) {
    uint8_t* p = (uint8_t*)&raw;
    for (size_t i = 0; i < sizeof(raw); i++) {
      seed = seed * 1103515245u + 12345u;
      p[i] = (uint8_t)(seed >> 16);
    }
    assert_note_invalid(&raw);
  }
  memset(&raw, 0, sizeof(raw));
  assert_note_invalid(&raw);
  memset(&raw, 0xFF, sizeof(raw));
  assert_note_invalid(&raw);
  assert_note_invalid(NULL);
}

void test_note_wrong_magic_or_crc_rejected(void) {
  system_health_note_t raw;
  system_health_note_make(&raw, SYSTEM_RESTART_PLANNED, "x", 5);
  raw.magic ^= 1u;
  assert_note_invalid(&raw);

  system_health_note_make(&raw, SYSTEM_RESTART_PLANNED, "x", 5);
  raw.uptimeSec++;  // CRC no longer matches
  assert_note_invalid(&raw);

  system_health_note_make(&raw, SYSTEM_RESTART_PLANNED, "x", 5);
  raw.crc ^= 0x80000000u;
  assert_note_invalid(&raw);
}

void test_note_cause_out_of_range_with_good_crc_rejected(void) {
  system_health_note_t raw;
  system_health_note_make(&raw, SYSTEM_RESTART_PLANNED, "x", 5);
  raw.cause = SYSTEM_RESTART_CAUSE_COUNT;
  raw.crc = system_health_crc32(&raw, offsetof(system_health_note_t, crc));
  assert_note_invalid(&raw);
}

void test_note_detail_without_nul_with_good_crc_rejected(void) {
  system_health_note_t raw;
  system_health_note_make(&raw, SYSTEM_RESTART_PLANNED, "x", 5);
  memset(raw.detail, 'A', sizeof(raw.detail));
  raw.crc = system_health_crc32(&raw, offsetof(system_health_note_t, crc));
  assert_note_invalid(&raw);
}

// ------------------------------------------------------------ classification

void test_classify_every_reason_and_cause(void) {
  for (int r = 0; r < SYSTEM_RESET_REASON_COUNT; r++) {
    for (int c = 0; c < SYSTEM_RESTART_CAUSE_COUNT; c++) {
      system_reset_reason_t reason = (system_reset_reason_t)r;
      system_restart_cause_t cause = (system_restart_cause_t)c;
      bool plannedCause = cause == SYSTEM_RESTART_PLANNED || cause == SYSTEM_RESTART_SAFE_MODE_RETRY ||
                          cause == SYSTEM_RESTART_USER_NORMAL_BOOT;
      system_reset_class_t expected;
      switch (reason) {
        case SYSTEM_RESET_PANIC:
        case SYSTEM_RESET_INT_WDT:
        case SYSTEM_RESET_TASK_WDT:
          expected = SYSTEM_RESET_CLASS_CRASH;
          break;
        case SYSTEM_RESET_WDT:  // ISS-047: a planned restart finished by the RTC watchdog
          expected = plannedCause ? SYSTEM_RESET_CLASS_PLANNED : SYSTEM_RESET_CLASS_CRASH;
          break;
        case SYSTEM_RESET_POWERON:
        case SYSTEM_RESET_EXT:
          expected = SYSTEM_RESET_CLASS_POWER;
          break;
        case SYSTEM_RESET_BROWNOUT:
          expected = SYSTEM_RESET_CLASS_BROWNOUT;
          break;
        case SYSTEM_RESET_SW:
          if (cause == SYSTEM_RESTART_HEALTH_WATCHDOG || cause == SYSTEM_RESTART_BOOT_OOM) {
            expected = SYSTEM_RESET_CLASS_CRASH;
          } else if (plannedCause) {
            expected = SYSTEM_RESET_CLASS_PLANNED;
          } else {
            expected = SYSTEM_RESET_CLASS_OTHER;
          }
          break;
        default:
          expected = SYSTEM_RESET_CLASS_OTHER;
          break;
      }
      char msg[64];
      snprintf(msg, sizeof(msg), "reason %d cause %d", r, c);
      TEST_ASSERT_EQUAL_MESSAGE(expected, system_health_classify(reason, cause), msg);
      bool recovered = reason == SYSTEM_RESET_WDT && plannedCause;
      TEST_ASSERT_EQUAL_MESSAGE(recovered, system_health_restart_recovered(reason, cause), msg);

      // Same through the boot update, with the note as firmware writes it.
      setUp();
      boot(reason, cause, "t");
      TEST_ASSERT_EQUAL_MESSAGE(expected, gDec.resetClass, msg);
      TEST_ASSERT_EQUAL_MESSAGE(recovered, gDec.restartRecovered, msg);
      TEST_ASSERT_EQUAL_MESSAGE(expected == SYSTEM_RESET_CLASS_CRASH ? 1 : 0, gRec.crashCount, msg);
      TEST_ASSERT_EQUAL_MESSAGE(expected == SYSTEM_RESET_CLASS_BROWNOUT ? 1 : 0, gRec.brownoutCount, msg);
      TEST_ASSERT_EQUAL_UINT32_MESSAGE(1, gRec.bootCount, msg);
    }
  }
}

void test_classify_without_note(void) {
  struct {
    system_reset_reason_t reason;
    system_reset_class_t cls;
  } cases[] = {
      {SYSTEM_RESET_UNKNOWN, SYSTEM_RESET_CLASS_OTHER},   {SYSTEM_RESET_POWERON, SYSTEM_RESET_CLASS_POWER},
      {SYSTEM_RESET_EXT, SYSTEM_RESET_CLASS_POWER},       {SYSTEM_RESET_SW, SYSTEM_RESET_CLASS_OTHER},
      {SYSTEM_RESET_PANIC, SYSTEM_RESET_CLASS_CRASH},     {SYSTEM_RESET_INT_WDT, SYSTEM_RESET_CLASS_CRASH},
      {SYSTEM_RESET_TASK_WDT, SYSTEM_RESET_CLASS_CRASH},  {SYSTEM_RESET_WDT, SYSTEM_RESET_CLASS_CRASH},
      {SYSTEM_RESET_DEEPSLEEP, SYSTEM_RESET_CLASS_OTHER}, {SYSTEM_RESET_BROWNOUT, SYSTEM_RESET_CLASS_BROWNOUT},
      {SYSTEM_RESET_SDIO, SYSTEM_RESET_CLASS_OTHER},
  };
  for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
    setUp();
    boot(cases[i].reason, SYSTEM_RESTART_NONE, NULL);
    TEST_ASSERT_EQUAL_MESSAGE(cases[i].cls, gDec.resetClass, system_reset_reason_name(cases[i].reason));
  }
}

// ISS-047, from the owner's hardware test: "reset wdt (crash), note planned
// (fault)". A planned restart whose reset the RTC watchdog finished (failed ROM
// boot after the CPU reset, or a hung shutdown handler) is planned: no crash
// counted, streak and last crash unchanged, no safe mode, but flagged.
void test_wdt_with_planned_note_is_planned_restart_recovered(void) {
  boot(SYSTEM_RESET_TASK_WDT, SYSTEM_RESTART_NONE, NULL);  // an earlier real crash
  boot(SYSTEM_RESET_PANIC, SYSTEM_RESTART_NONE, NULL);
  TEST_ASSERT_EQUAL_UINT8(2, gRec.crashStreak);
  system_health_crash_t before = gRec.lastCrash;

  boot(SYSTEM_RESET_WDT, SYSTEM_RESTART_PLANNED, "fault");
  TEST_ASSERT_EQUAL(SYSTEM_RESET_CLASS_PLANNED, gDec.resetClass);
  TEST_ASSERT_TRUE(gDec.restartRecovered);
  TEST_ASSERT_FALSE(gDec.safeMode);
  TEST_ASSERT_EQUAL_STRING("", gDec.reason);
  TEST_ASSERT_EQUAL_UINT8(2, gRec.crashStreak);
  TEST_ASSERT_EQUAL_UINT32(2, gRec.crashCount);
  TEST_ASSERT_EQUAL_UINT32(3, gRec.bootCount);
  TEST_ASSERT_EQUAL_MEMORY(&before, &gRec.lastCrash, sizeof(before));  // no "watchdog (fault)"

  // Each planned-class cause, repeated: never a crash, never safe mode.
  const system_restart_cause_t planned[] = {SYSTEM_RESTART_PLANNED, SYSTEM_RESTART_SAFE_MODE_RETRY,
                                            SYSTEM_RESTART_USER_NORMAL_BOOT};
  for (size_t i = 0; i < sizeof(planned) / sizeof(planned[0]); i++) {
    for (int n = 0; n < 4; n++) {
      boot(SYSTEM_RESET_WDT, planned[i], "x");
      TEST_ASSERT_EQUAL(SYSTEM_RESET_CLASS_PLANNED, gDec.resetClass);
      TEST_ASSERT_TRUE(gDec.restartRecovered);
      TEST_ASSERT_FALSE(gDec.safeMode);
    }
  }
  TEST_ASSERT_EQUAL_UINT8(2, gRec.crashStreak);
  TEST_ASSERT_EQUAL_UINT32(2, gRec.crashCount);
}

// The rule needs both: reset reason wdt AND a planned note. Anything else
// that was a crash stays one, and is not flagged.
void test_wdt_without_planned_note_and_other_crashes_stay_crash(void) {
  struct {
    system_reset_reason_t reason;
    system_restart_cause_t cause;
    const char* detail; // NULL with cause NONE: no note at all
  } cases[] = {
      {SYSTEM_RESET_WDT, SYSTEM_RESTART_HEALTH_WATCHDOG, "acquisition"}, // our watchdog restart hung
      {SYSTEM_RESET_WDT, SYSTEM_RESTART_BOOT_OOM, "web"},
      {SYSTEM_RESET_WDT, SYSTEM_RESTART_NONE, ""},  // breadcrumb only: no restart was requested
      {SYSTEM_RESET_WDT, SYSTEM_RESTART_NONE, NULL}, // no note
      // Real crashes during or outside a restart: the app was running.
      {SYSTEM_RESET_PANIC, SYSTEM_RESTART_PLANNED, "fault"},
      {SYSTEM_RESET_INT_WDT, SYSTEM_RESTART_PLANNED, "fault"},
      {SYSTEM_RESET_TASK_WDT, SYSTEM_RESTART_PLANNED, "fault"},
      {SYSTEM_RESET_TASK_WDT, SYSTEM_RESTART_SAFE_MODE_RETRY, ""},
      {SYSTEM_RESET_INT_WDT, SYSTEM_RESTART_USER_NORMAL_BOOT, ""},
  };
  for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
    char msg[64];
    snprintf(msg, sizeof(msg), "case %u: %s / %s", (unsigned)i, system_reset_reason_name(cases[i].reason),
             system_restart_cause_name(cases[i].cause));
    setUp();
    boot(cases[i].reason, cases[i].cause, cases[i].detail);
    TEST_ASSERT_EQUAL_MESSAGE(SYSTEM_RESET_CLASS_CRASH, gDec.resetClass, msg);
    TEST_ASSERT_FALSE_MESSAGE(gDec.restartRecovered, msg);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(1, gRec.crashCount, msg);
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(1, gRec.crashStreak, msg);
    TEST_ASSERT_EQUAL_MESSAGE(cases[i].reason, gRec.lastCrash.resetReason, msg);
  }
}

// An invalid note (bad CRC) carries no cause: wdt stays a crash.
void test_wdt_with_invalid_note_struct_stays_crash(void) {
  system_health_note_info_t n;
  memset(&n, 0, sizeof(n));
  n.valid = false;
  n.cause = SYSTEM_RESTART_PLANNED;  // must not count: not valid
  system_health_on_boot(&gRec, SYSTEM_RESET_WDT, &n, &gRec, &gDec);
  TEST_ASSERT_EQUAL(SYSTEM_RESET_CLASS_CRASH, gDec.resetClass);
  TEST_ASSERT_FALSE(gDec.restartRecovered);
}

void test_out_of_range_reason_is_unknown_other(void) {
  system_health_on_boot(&gRec, (system_reset_reason_t)55, NULL, &gRec, &gDec);
  TEST_ASSERT_EQUAL(SYSTEM_RESET_CLASS_OTHER, gDec.resetClass);
  TEST_ASSERT_EQUAL(SYSTEM_RESET_CLASS_OTHER, system_health_classify((system_reset_reason_t)55, SYSTEM_RESTART_BOOT_OOM));
  TEST_ASSERT_EQUAL(0, gRec.crashCount);
}

void test_sw_with_garbage_note_is_other_not_crash(void) {
  system_health_note_t raw;
  memset(&raw, 0x5A, sizeof(raw));
  system_health_note_info_t n;
  system_health_note_read(&raw, &n);
  gRec.crashStreak = 2;
  system_health_on_boot(&gRec, SYSTEM_RESET_SW, &n, &gRec, &gDec);
  TEST_ASSERT_EQUAL(SYSTEM_RESET_CLASS_OTHER, gDec.resetClass);
  TEST_ASSERT_EQUAL(0, gRec.crashCount);
  TEST_ASSERT_EQUAL(2, gRec.crashStreak);
  TEST_ASSERT_FALSE(gDec.safeMode);
}

void test_sw_with_invalid_note_struct_ignores_its_cause(void) {
  system_health_note_info_t n;
  memset(&n, 0, sizeof(n));
  n.valid = false;
  n.cause = SYSTEM_RESTART_HEALTH_WATCHDOG;  // must not count: not valid
  system_health_on_boot(&gRec, SYSTEM_RESET_SW, &n, &gRec, &gDec);
  TEST_ASSERT_EQUAL(SYSTEM_RESET_CLASS_OTHER, gDec.resetClass);
}

void test_sw_with_breadcrumb_note_is_other(void) {
  boot(SYSTEM_RESET_SW, SYSTEM_RESTART_NONE, "");
  TEST_ASSERT_EQUAL(SYSTEM_RESET_CLASS_OTHER, gDec.resetClass);
  TEST_ASSERT_EQUAL(0, gRec.crashCount);
}

// ------------------------------------------------------------ counting

void test_boot_count_increments_every_boot(void) {
  boot(SYSTEM_RESET_POWERON, SYSTEM_RESTART_NONE, NULL);
  boot(SYSTEM_RESET_SW, SYSTEM_RESTART_PLANNED, NULL);
  crash();
  boot(SYSTEM_RESET_BROWNOUT, SYSTEM_RESTART_NONE, NULL);
  TEST_ASSERT_EQUAL_UINT32(4, gRec.bootCount);
  TEST_ASSERT_EQUAL_UINT32(1, gRec.crashCount);
  TEST_ASSERT_EQUAL_UINT32(1, gRec.brownoutCount);
}

void test_brownout_not_counted_as_crash_and_keeps_streak(void) {
  gRec.crashStreak = 2;
  boot(SYSTEM_RESET_BROWNOUT, SYSTEM_RESTART_NONE, NULL);
  TEST_ASSERT_EQUAL(SYSTEM_RESET_CLASS_BROWNOUT, gDec.resetClass);
  TEST_ASSERT_EQUAL_UINT32(0, gRec.crashCount);
  TEST_ASSERT_EQUAL_UINT32(1, gRec.brownoutCount);
  TEST_ASSERT_EQUAL(2, gRec.crashStreak);
  TEST_ASSERT_FALSE(gDec.safeMode);
}

void test_crash_fills_last_crash_from_note(void) {
  gRec.bootCount = 9;
  boot(SYSTEM_RESET_SW, SYSTEM_RESTART_HEALTH_WATCHDOG, "acquisition");
  const system_health_crash_t* c = &gRec.lastCrash;
  TEST_ASSERT_EQUAL(SYSTEM_RESET_SW, c->resetReason);
  TEST_ASSERT_EQUAL(SYSTEM_RESTART_HEALTH_WATCHDOG, c->noteCause);
  TEST_ASSERT_EQUAL_STRING("acquisition", c->detail);
  TEST_ASSERT_EQUAL_UINT32(42, c->uptimeSec);
  TEST_ASSERT_EQUAL_UINT32(9, c->bootCount);  // the boot that crashed
  TEST_ASSERT_EQUAL_UINT32(10, gRec.bootCount);
}

void test_panic_with_breadcrumb_gets_uptime(void) {
  system_health_note_info_t n = note_of(SYSTEM_RESTART_NONE, "", 300);
  system_health_on_boot(&gRec, SYSTEM_RESET_PANIC, &n, &gRec, &gDec);
  TEST_ASSERT_EQUAL(SYSTEM_RESET_CLASS_CRASH, gDec.resetClass);
  TEST_ASSERT_EQUAL_UINT32(300, gRec.lastCrash.uptimeSec);
  TEST_ASSERT_EQUAL(SYSTEM_RESTART_NONE, gRec.lastCrash.noteCause);
  TEST_ASSERT_EQUAL_STRING("", gRec.lastCrash.detail);
}

void test_panic_without_note_uptime_unknown(void) {
  memset(&gRec.lastCrash, 0x11, sizeof(gRec.lastCrash));  // old crash: overwritten entirely
  gRec.lastCrash.detail[5] = '\0';
  crash();
  TEST_ASSERT_EQUAL_UINT32(0, gRec.lastCrash.uptimeSec);
  TEST_ASSERT_EQUAL(SYSTEM_RESET_PANIC, gRec.lastCrash.resetReason);
  TEST_ASSERT_EQUAL_STRING("", gRec.lastCrash.detail);
}

void test_non_crash_keeps_last_crash(void) {
  boot(SYSTEM_RESET_SW, SYSTEM_RESTART_BOOT_OOM, "web server init");
  system_health_crash_t before = gRec.lastCrash;
  boot(SYSTEM_RESET_POWERON, SYSTEM_RESTART_NONE, NULL);
  boot(SYSTEM_RESET_SW, SYSTEM_RESTART_PLANNED, "x");
  TEST_ASSERT_EQUAL_MEMORY(&before, &gRec.lastCrash, sizeof(before));
}

void test_counters_saturate(void) {
  gRec.bootCount = UINT32_MAX;
  gRec.crashCount = UINT32_MAX;
  gRec.brownoutCount = UINT32_MAX;
  gRec.crashStreak = UINT8_MAX;
  crash();
  TEST_ASSERT_EQUAL_UINT32(UINT32_MAX, gRec.bootCount);
  TEST_ASSERT_EQUAL_UINT32(UINT32_MAX, gRec.crashCount);
  TEST_ASSERT_EQUAL(UINT8_MAX, gRec.crashStreak);
  TEST_ASSERT_TRUE(gDec.safeMode);
  boot(SYSTEM_RESET_BROWNOUT, SYSTEM_RESTART_NONE, NULL);
  TEST_ASSERT_EQUAL_UINT32(UINT32_MAX, gRec.brownoutCount);
}

void test_streak_counts_and_saturates_at_255(void) {
  for (int i = 1; i <= 300; i++) {
    crash();
    TEST_ASSERT_EQUAL(i < 255 ? i : 255, gRec.crashStreak);
  }
  TEST_ASSERT_EQUAL_UINT32(300, gRec.crashCount);
}

void test_prev_and_next_may_differ(void) {
  system_health_record_t prev;
  memset(&prev, 0, sizeof(prev));
  prev.bootCount = 5;
  prev.crashStreak = 1;
  system_health_record_t next;
  memset(&next, 0xEE, sizeof(next));
  system_health_on_boot(&prev, SYSTEM_RESET_INT_WDT, NULL, &next, &gDec);
  TEST_ASSERT_EQUAL_UINT32(5, prev.bootCount);  // untouched
  TEST_ASSERT_EQUAL_UINT32(6, next.bootCount);
  TEST_ASSERT_EQUAL(2, next.crashStreak);
}

void test_null_arguments_are_no_ops(void) {
  system_health_on_boot(NULL, SYSTEM_RESET_PANIC, NULL, &gRec, &gDec);
  system_health_on_boot(&gRec, SYSTEM_RESET_PANIC, NULL, NULL, &gDec);
  system_health_on_boot(&gRec, SYSTEM_RESET_PANIC, NULL, &gRec, NULL);
  TEST_ASSERT_EQUAL_UINT32(0, gRec.bootCount);
  TEST_ASSERT_FALSE(system_health_mark_stable(NULL));
  system_health_note_make(NULL, SYSTEM_RESTART_PLANNED, "x", 0);
  system_health_note_read(NULL, NULL);
  system_health_blob_encode(NULL, NULL);
  TEST_ASSERT_FALSE(system_health_blob_decode(NULL, 0, NULL));
  system_health_describe_crash(NULL, NULL, 0);
}

// ------------------------------------------------------------ safe mode

void test_threshold_is_three_crashes_in_a_row(void) {
  crash();
  TEST_ASSERT_FALSE(gDec.safeMode);
  TEST_ASSERT_EQUAL_STRING("", gDec.reason);
  crash();
  TEST_ASSERT_FALSE(gDec.safeMode);
  crash();
  TEST_ASSERT_TRUE(gDec.safeMode);
  TEST_ASSERT_EQUAL(SYSTEM_SAFE_MODE_CRASH_STREAK, gRec.crashStreak);
}

void test_reason_text_names_streak_and_last_crash(void) {
  gRec.crashStreak = 2;
  boot(SYSTEM_RESET_SW, SYSTEM_RESTART_HEALTH_WATCHDOG, "acquisition");
  TEST_ASSERT_TRUE(gDec.safeMode);
  TEST_ASSERT_EQUAL_STRING("3 crashes in a row, last: task watchdog (acquisition)", gDec.reason);
}

void test_reason_text_worst_case_fits(void) {
  gRec.crashStreak = 254;
  boot(SYSTEM_RESET_SW, SYSTEM_RESTART_BOOT_OOM, "event handler register and more");
  TEST_ASSERT_TRUE(gDec.safeMode);
  TEST_ASSERT_TRUE(strlen(gDec.reason) < SYSTEM_HEALTH_REASON_LEN);
  TEST_ASSERT_EQUAL_STRING("255 crashes in a row, last: out of memory at boot (event handler register )",
                           gDec.reason);
}

// A non-crash reset while the streak is >= 3 boots normally once; a crash
// in that boot (before stable) goes straight back to safe mode.
static void check_one_attempt(system_reset_reason_t reason, system_restart_cause_t cause) {
  setUp();
  crash();
  crash();
  crash();
  TEST_ASSERT_TRUE(gDec.safeMode);

  boot(reason, cause, cause == SYSTEM_RESTART_NONE ? NULL : "x");
  TEST_ASSERT_FALSE_MESSAGE(gDec.safeMode, system_reset_reason_name(reason));
  TEST_ASSERT_EQUAL_MESSAGE(3, gRec.crashStreak, system_reset_reason_name(reason));

  crash();
  TEST_ASSERT_TRUE_MESSAGE(gDec.safeMode, system_reset_reason_name(reason));
  TEST_ASSERT_EQUAL(4, gRec.crashStreak);
}

void test_one_normal_attempt_after_non_crash_resets(void) {
  check_one_attempt(SYSTEM_RESET_POWERON, SYSTEM_RESTART_NONE);
  check_one_attempt(SYSTEM_RESET_EXT, SYSTEM_RESTART_NONE);
  check_one_attempt(SYSTEM_RESET_SW, SYSTEM_RESTART_PLANNED);
  check_one_attempt(SYSTEM_RESET_SW, SYSTEM_RESTART_SAFE_MODE_RETRY);
  check_one_attempt(SYSTEM_RESET_SW, SYSTEM_RESTART_USER_NORMAL_BOOT);
  check_one_attempt(SYSTEM_RESET_BROWNOUT, SYSTEM_RESTART_NONE);
  check_one_attempt(SYSTEM_RESET_SW, SYSTEM_RESTART_NONE);  // other: SW without note
  check_one_attempt(SYSTEM_RESET_UNKNOWN, SYSTEM_RESTART_NONE);
  check_one_attempt(SYSTEM_RESET_DEEPSLEEP, SYSTEM_RESTART_NONE);
}

void test_stable_resets_streak_then_three_new_crashes_needed(void) {
  crash();
  crash();
  crash();
  TEST_ASSERT_TRUE(gDec.safeMode);
  boot(SYSTEM_RESET_SW, SYSTEM_RESTART_USER_NORMAL_BOOT, NULL);
  TEST_ASSERT_TRUE(system_health_mark_stable(&gRec));
  TEST_ASSERT_EQUAL(0, gRec.crashStreak);
  TEST_ASSERT_EQUAL_UINT32(3, gRec.crashCount);  // history kept

  crash();
  TEST_ASSERT_FALSE(gDec.safeMode);
  crash();
  TEST_ASSERT_FALSE(gDec.safeMode);
  crash();
  TEST_ASSERT_TRUE(gDec.safeMode);
}

void test_mark_stable_with_zero_streak_needs_no_write(void) {
  TEST_ASSERT_FALSE(system_health_mark_stable(&gRec));
  gRec.crashStreak = 1;
  TEST_ASSERT_TRUE(system_health_mark_stable(&gRec));
  TEST_ASSERT_FALSE(system_health_mark_stable(&gRec));
}

void test_every_crash_kind_counts_toward_safe_mode(void) {
  crash();                                                           // panic
  boot(SYSTEM_RESET_TASK_WDT, SYSTEM_RESTART_NONE, NULL);            // hardware TWDT
  TEST_ASSERT_FALSE(gDec.safeMode);
  boot(SYSTEM_RESET_SW, SYSTEM_RESTART_BOOT_OOM, "web server init"); // OOM restart
  TEST_ASSERT_TRUE(gDec.safeMode);
  TEST_ASSERT_EQUAL_STRING("3 crashes in a row, last: out of memory at boot (web server init)", gDec.reason);
}

void test_safe_mode_boot_that_crashes_stays_in_safe_mode(void) {
  gRec.crashStreak = 3;
  crash();
  TEST_ASSERT_TRUE(gDec.safeMode);
  crash();
  TEST_ASSERT_TRUE(gDec.safeMode);
  TEST_ASSERT_EQUAL(5, gRec.crashStreak);
}

// ------------------------------------------------------------ describe

void test_describe_crash_kinds(void) {
  struct {
    uint8_t reason;
    uint8_t cause;
    const char* detail;
    const char* expected;
  } cases[] = {
      {SYSTEM_RESET_PANIC, SYSTEM_RESTART_NONE, "", "panic"},
      {SYSTEM_RESET_INT_WDT, SYSTEM_RESTART_NONE, "", "interrupt watchdog"},
      {SYSTEM_RESET_TASK_WDT, SYSTEM_RESTART_NONE, "", "hardware task watchdog"},
      {SYSTEM_RESET_WDT, SYSTEM_RESTART_NONE, "", "watchdog"},
      {SYSTEM_RESET_SW, SYSTEM_RESTART_HEALTH_WATCHDOG, "mqtt", "task watchdog (mqtt)"},
      {SYSTEM_RESET_SW, SYSTEM_RESTART_BOOT_OOM, "", "out of memory at boot"},
      {SYSTEM_RESET_SW, SYSTEM_RESTART_PLANNED, "", "software reset"},
      {SYSTEM_RESET_PANIC, SYSTEM_RESTART_HEALTH_WATCHDOG, "wifi", "panic (wifi)"},
      {SYSTEM_RESET_BROWNOUT, SYSTEM_RESTART_NONE, "", "brownout"},
      {200, SYSTEM_RESTART_NONE, "", "unknown"},
  };
  for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
    system_health_crash_t c;
    memset(&c, 0, sizeof(c));
    c.resetReason = cases[i].reason;
    c.noteCause = cases[i].cause;
    strncpy(c.detail, cases[i].detail, sizeof(c.detail) - 1);
    char buf[SYSTEM_HEALTH_REASON_LEN];
    system_health_describe_crash(&c, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING(cases[i].expected, buf);
  }
}

void test_describe_truncates_to_buffer(void) {
  system_health_crash_t c;
  memset(&c, 0, sizeof(c));
  c.resetReason = SYSTEM_RESET_SW;
  c.noteCause = SYSTEM_RESTART_HEALTH_WATCHDOG;
  strcpy(c.detail, "acquisition");
  char buf[8];
  system_health_describe_crash(&c, buf, sizeof(buf));
  TEST_ASSERT_EQUAL_STRING("task wa", buf);  // 7 chars + NUL
  memset(c.detail, 'Z', sizeof(c.detail));  // no NUL: bounded copy
  char big[SYSTEM_HEALTH_REASON_LEN];
  system_health_describe_crash(&c, big, sizeof(big));
  TEST_ASSERT_EQUAL_STRING("task watchdog (ZZZZZZZZZZZZZZZZZZZZZZZ)", big);
}

// ------------------------------------------------------------ storage blob

static system_health_record_t sample_record(void) {
  system_health_record_t r;
  memset(&r, 0, sizeof(r));
  r.bootCount = 17;
  r.crashCount = 4;
  r.brownoutCount = 2;
  r.crashStreak = 3;
  r.lastCrash.uptimeSec = 99;
  r.lastCrash.bootCount = 16;
  r.lastCrash.resetReason = SYSTEM_RESET_SW;
  r.lastCrash.noteCause = SYSTEM_RESTART_HEALTH_WATCHDOG;
  strcpy(r.lastCrash.detail, "publisher");
  return r;
}

void test_blob_roundtrip(void) {
  system_health_record_t r = sample_record();
  system_health_blob_t blob;
  system_health_blob_encode(&r, &blob);
  TEST_ASSERT_EQUAL_HEX32(SYSTEM_HEALTH_RECORD_MAGIC, blob.magic);
  TEST_ASSERT_EQUAL(SYSTEM_HEALTH_RECORD_VERSION, blob.version);
  system_health_record_t out;
  TEST_ASSERT_TRUE(system_health_blob_decode(&blob, sizeof(blob), &out));
  TEST_ASSERT_EQUAL_MEMORY(&r, &out, sizeof(r));
}

void test_blob_unaligned_source_decodes(void) {
  system_health_record_t r = sample_record();
  system_health_blob_t blob;
  system_health_blob_encode(&r, &blob);
  static uint8_t buf[sizeof(blob) + 1];
  memcpy(buf + 1, &blob, sizeof(blob));
  system_health_record_t out;
  TEST_ASSERT_TRUE(system_health_blob_decode(buf + 1, sizeof(blob), &out));
  TEST_ASSERT_EQUAL_UINT32(17, out.bootCount);
}

static void assert_blob_rejected(const system_health_blob_t* blob, size_t len) {
  system_health_record_t out;
  memset(&out, 0x77, sizeof(out));
  TEST_ASSERT_FALSE(system_health_blob_decode(blob, len, &out));
  system_health_record_t zero;
  memset(&zero, 0, sizeof(zero));
  TEST_ASSERT_EQUAL_MEMORY(&zero, &out, sizeof(out));
}

void test_blob_version_mismatch_rejected(void) {
  system_health_record_t r = sample_record();
  system_health_blob_t blob;
  system_health_blob_encode(&r, &blob);
  blob.version = SYSTEM_HEALTH_RECORD_VERSION + 1;
  blob.crc = system_health_crc32(&blob, offsetof(system_health_blob_t, crc));  // otherwise valid
  assert_blob_rejected(&blob, sizeof(blob));
}

void test_blob_size_or_magic_mismatch_rejected(void) {
  system_health_record_t r = sample_record();
  system_health_blob_t blob;
  system_health_blob_encode(&r, &blob);
  blob.size = (uint16_t)(blob.size - 4);
  blob.crc = system_health_crc32(&blob, offsetof(system_health_blob_t, crc));
  assert_blob_rejected(&blob, sizeof(blob));

  system_health_blob_encode(&r, &blob);
  blob.magic = 0;
  blob.crc = system_health_crc32(&blob, offsetof(system_health_blob_t, crc));
  assert_blob_rejected(&blob, sizeof(blob));
}

void test_blob_corrupt_crc_or_length_rejected(void) {
  system_health_record_t r = sample_record();
  system_health_blob_t blob;
  system_health_blob_encode(&r, &blob);
  blob.rec.crashStreak = 0;  // flipped without a new CRC
  assert_blob_rejected(&blob, sizeof(blob));

  system_health_blob_encode(&r, &blob);
  assert_blob_rejected(&blob, sizeof(blob) - 1);
  assert_blob_rejected(&blob, 0);
  assert_blob_rejected(NULL, sizeof(blob));

  memset(&blob, 0xFF, sizeof(blob));  // erased flash / garbage RTC
  assert_blob_rejected(&blob, sizeof(blob));
}

void test_blob_decode_sanitises_fields_with_good_crc(void) {
  system_health_record_t r = sample_record();
  r.lastCrash.resetReason = 99;
  r.lastCrash.noteCause = 99;
  memset(r.lastCrash.detail, 0x01, sizeof(r.lastCrash.detail));  // no NUL, non-printable
  system_health_blob_t blob;
  system_health_blob_encode(&r, &blob);
  system_health_record_t out;
  TEST_ASSERT_TRUE(system_health_blob_decode(&blob, sizeof(blob), &out));
  TEST_ASSERT_EQUAL(SYSTEM_RESET_UNKNOWN, out.lastCrash.resetReason);
  TEST_ASSERT_EQUAL(SYSTEM_RESTART_NONE, out.lastCrash.noteCause);
  TEST_ASSERT_EQUAL(SYSTEM_HEALTH_DETAIL_LEN - 1, strlen(out.lastCrash.detail));
  TEST_ASSERT_EQUAL('?', out.lastCrash.detail[0]);
}

// ADR 0022: defaultsBoot lives in a former reserved byte (same version/size).
void test_blob_defaults_flag_roundtrip_and_sanitised(void) {
  system_health_record_t r = sample_record();
  system_health_blob_t blob;
  system_health_record_t out;

  r.defaultsBoot = 1;
  system_health_blob_encode(&r, &blob);
  TEST_ASSERT_TRUE(system_health_blob_decode(&blob, sizeof(blob), &out));
  TEST_ASSERT_EQUAL_UINT8(1, out.defaultsBoot);

  r.defaultsBoot = 0;  // older blobs: the byte was reserved, always 0
  system_health_blob_encode(&r, &blob);
  TEST_ASSERT_TRUE(system_health_blob_decode(&blob, sizeof(blob), &out));
  TEST_ASSERT_EQUAL_UINT8(0, out.defaultsBoot);

  r.lastBootSafe = 1;
  system_health_blob_encode(&r, &blob);
  TEST_ASSERT_TRUE(system_health_blob_decode(&blob, sizeof(blob), &out));
  TEST_ASSERT_EQUAL_UINT8(1, out.lastBootSafe);

  r.defaultsBoot = 7;  // anything but 1 (good CRC): not a defaults boot
  r.lastBootSafe = 9;
  r.reserved[0] = 0xEE;
  system_health_blob_encode(&r, &blob);
  TEST_ASSERT_TRUE(system_health_blob_decode(&blob, sizeof(blob), &out));
  TEST_ASSERT_EQUAL_UINT8(0, out.defaultsBoot);
  TEST_ASSERT_EQUAL_UINT8(0, out.lastBootSafe);
  TEST_ASSERT_EQUAL_UINT8(0, out.reserved[0]);
}

// ------------------------------------------------------------ record selection

void test_select_nvs_only_rtc_only_none(void) {
  system_health_record_t a = sample_record();
  system_health_record_t out;
  TEST_ASSERT_EQUAL(SYSTEM_HEALTH_SRC_NVS, system_health_record_select(&a, NULL, &out));
  TEST_ASSERT_EQUAL_UINT32(17, out.bootCount);
  TEST_ASSERT_EQUAL(SYSTEM_HEALTH_SRC_RTC, system_health_record_select(NULL, &a, &out));
  TEST_ASSERT_EQUAL_UINT32(17, out.bootCount);
  memset(&out, 0x33, sizeof(out));
  TEST_ASSERT_EQUAL(SYSTEM_HEALTH_SRC_FRESH, system_health_record_select(NULL, NULL, &out));
  system_health_record_t zero;
  memset(&zero, 0, sizeof(zero));
  TEST_ASSERT_EQUAL_MEMORY(&zero, &out, sizeof(out));
}

void test_select_newer_mirror_wins(void) {
  system_health_record_t nvs = sample_record();
  system_health_record_t rtc = sample_record();
  rtc.bootCount = 18;  // the NVS write at the last boot failed
  rtc.crashStreak = 4;
  system_health_record_t out;
  TEST_ASSERT_EQUAL(SYSTEM_HEALTH_SRC_RTC, system_health_record_select(&nvs, &rtc, &out));
  TEST_ASSERT_EQUAL(4, out.crashStreak);

  rtc.bootCount = 5;  // cannot happen while the mirror is kept in step; NVS wins
  TEST_ASSERT_EQUAL(SYSTEM_HEALTH_SRC_NVS, system_health_record_select(&nvs, &rtc, &out));
  TEST_ASSERT_EQUAL(3, out.crashStreak);
}

void test_select_tie_goes_to_mirror(void) {
  // The "stable" NVS write failed: same bootCount, only the mirror has the
  // cleared streak.
  system_health_record_t nvs = sample_record();
  system_health_record_t rtc = sample_record();
  rtc.crashStreak = 0;
  system_health_record_t out;
  TEST_ASSERT_EQUAL(SYSTEM_HEALTH_SRC_RTC, system_health_record_select(&nvs, &rtc, &out));
  TEST_ASSERT_EQUAL(0, out.crashStreak);
}

// Storage lost (NVS broken, no write possible): the RTC mirror alone still
// detects a crash loop.
void test_crash_loop_detected_from_mirror_alone(void) {
  system_health_blob_t mirror;
  memset(&mirror, 0xAB, sizeof(mirror));  // garbage after power-on
  for (int i = 0; i < 3; i++) {
    system_health_record_t rtc;
    bool ok = system_health_blob_decode(&mirror, sizeof(mirror), &rtc);
    system_health_record_t cur;
    system_health_record_select(NULL, ok ? &rtc : NULL, &cur);
    system_health_on_boot(&cur, i == 0 ? SYSTEM_RESET_POWERON : SYSTEM_RESET_PANIC, NULL, &cur, &gDec);
    system_health_blob_encode(&cur, &mirror);
  }
  // power-on, panic, panic: streak 2
  TEST_ASSERT_FALSE(gDec.safeMode);
  system_health_record_t rtc;
  TEST_ASSERT_TRUE(system_health_blob_decode(&mirror, sizeof(mirror), &rtc));
  system_health_on_boot(&rtc, SYSTEM_RESET_TASK_WDT, NULL, &rtc, &gDec);
  TEST_ASSERT_TRUE(gDec.safeMode);
}

// ------------------------------------------------------------ NVS write policy

static system_health_record_t rec_with(uint32_t bootCount, uint8_t streak) {
  system_health_record_t r;
  memset(&r, 0, sizeof(r));
  r.bootCount = bootCount;
  r.crashStreak = streak;
  return r;
}

void test_nvs_write_policy_rules(void) {
  system_health_record_t nvs = rec_with(100, 0);
  system_health_record_t next = rec_with(101, 0);
  const system_health_nvs_read_t OK = SYSTEM_HEALTH_NVS_READ_OK;

  // read error: never, whatever changed
  next.crashStreak = 3;
  TEST_ASSERT_FALSE(system_health_nvs_write_needed(SYSTEM_HEALTH_NVS_READ_ERROR, &nvs, &next));
  TEST_ASSERT_FALSE(system_health_nvs_write_needed(SYSTEM_HEALTH_NVS_READ_ERROR, NULL, &next));
  TEST_ASSERT_FALSE(system_health_nvs_write_needed((system_health_nvs_read_t)9, NULL, &next));
  // nothing valid in NVS: always
  TEST_ASSERT_TRUE(system_health_nvs_write_needed(OK, NULL, &next));
  TEST_ASSERT_TRUE(system_health_nvs_write_needed(SYSTEM_HEALTH_NVS_READ_NONE, NULL, &next));
  TEST_ASSERT_FALSE(system_health_nvs_write_needed(OK, &nvs, NULL));

  // same capped streak, small lag: no
  next.crashStreak = 0;
  TEST_ASSERT_FALSE(system_health_nvs_write_needed(OK, &nvs, &next));
  // streak steps up to the threshold: yes
  for (uint8_t s = 1; s <= SYSTEM_SAFE_MODE_CRASH_STREAK; s++) {
    nvs.crashStreak = (uint8_t)(s - 1);
    next.crashStreak = s;
    TEST_ASSERT_TRUE(system_health_nvs_write_needed(OK, &nvs, &next));
  }
  // safe mode up to the defaults threshold (ADR 0022): yes
  for (uint8_t s = SYSTEM_SAFE_MODE_CRASH_STREAK + 1; s <= SYSTEM_DEFAULTS_BOOT_CRASH_STREAK; s++) {
    nvs.crashStreak = (uint8_t)(s - 1);
    next.crashStreak = s;
    TEST_ASSERT_TRUE(system_health_nvs_write_needed(OK, &nvs, &next));
  }
  // above the defaults threshold: no (only the lag rule)
  nvs.crashStreak = 5;
  next.crashStreak = 6;
  TEST_ASSERT_FALSE(system_health_nvs_write_needed(OK, &nvs, &next));
  nvs.crashStreak = 7;
  next.crashStreak = 200;
  TEST_ASSERT_FALSE(system_health_nvs_write_needed(OK, &nvs, &next));
  // mode flags (ADR 0022) are never a reason of their own (wear; they ride
  // along with the streak writes, see header)
  next.defaultsBoot = 1;
  TEST_ASSERT_FALSE(system_health_nvs_write_needed(OK, &nvs, &next));
  nvs.defaultsBoot = 1;
  TEST_ASSERT_FALSE(system_health_nvs_write_needed(OK, &nvs, &next));
  next.defaultsBoot = 0;
  TEST_ASSERT_FALSE(system_health_nvs_write_needed(OK, &nvs, &next));
  nvs.defaultsBoot = 0;
  // lastBootSafe is never a reason of its own (RTC mirror only, see header)
  next.lastBootSafe = 1;
  TEST_ASSERT_FALSE(system_health_nvs_write_needed(OK, &nvs, &next));
  nvs.lastBootSafe = 1;
  next.lastBootSafe = 0;
  TEST_ASSERT_FALSE(system_health_nvs_write_needed(OK, &nvs, &next));
  nvs.lastBootSafe = 0;
  // NVS below the threshold, next above it (a write was lost): yes
  nvs.crashStreak = 2;
  next.crashStreak = 5;
  TEST_ASSERT_TRUE(system_health_nvs_write_needed(OK, &nvs, &next));
  // stable clear: yes
  nvs.crashStreak = 9;
  next.crashStreak = 0;
  TEST_ASSERT_TRUE(system_health_nvs_write_needed(OK, &nvs, &next));

  // lag
  nvs.crashStreak = 0;
  next.crashStreak = 0;
  next.bootCount = 100 + SYSTEM_HEALTH_NVS_MAX_LAG_BOOTS - 1;
  TEST_ASSERT_FALSE(system_health_nvs_write_needed(OK, &nvs, &next));
  next.bootCount = 100 + SYSTEM_HEALTH_NVS_MAX_LAG_BOOTS;
  TEST_ASSERT_TRUE(system_health_nvs_write_needed(OK, &nvs, &next));
  next.bootCount = 99;  // NVS ahead: resync
  TEST_ASSERT_TRUE(system_health_nvs_write_needed(OK, &nvs, &next));
  // saturated counters do not write forever
  nvs.bootCount = UINT32_MAX;
  next.bootCount = UINT32_MAX;
  TEST_ASSERT_FALSE(system_health_nvs_write_needed(OK, &nvs, &next));
}

// Boot flow as system_health_boot() does it, with simulated flash and RTC.
typedef struct {
  bool nvsHas;
  system_health_blob_t nvs;
  system_health_blob_t mirror;
  int nvsWrites;
  system_health_record_t cur;
  system_health_decision_t dec;
} sim_t;

static void sim_init(sim_t* s) {
  memset(s, 0, sizeof(*s));
  memset(&s->mirror, 0xA5, sizeof(s->mirror));  // garbage after power-on
}

static void sim_boot(sim_t* s, system_reset_reason_t reason, bool readError) {
  if (reason == SYSTEM_RESET_POWERON) memset(&s->mirror, 0x5A, sizeof(s->mirror));
  system_health_nvs_read_t read;
  system_health_record_t nvsRec, rtcRec;
  bool nvsValid = false;
  if (readError) {
    read = SYSTEM_HEALTH_NVS_READ_ERROR;
  } else if (!s->nvsHas) {
    read = SYSTEM_HEALTH_NVS_READ_NONE;
  } else {
    read = SYSTEM_HEALTH_NVS_READ_OK;
    nvsValid = system_health_blob_decode(&s->nvs, sizeof(s->nvs), &nvsRec);
  }
  bool rtcValid = system_health_blob_decode(&s->mirror, sizeof(s->mirror), &rtcRec);
  system_health_record_select(nvsValid ? &nvsRec : NULL, rtcValid ? &rtcRec : NULL, &s->cur);
  system_health_on_boot(&s->cur, reason, NULL, &s->cur, &s->dec);
  system_health_blob_encode(&s->cur, &s->mirror);
  if (system_health_nvs_write_needed(read, nvsValid ? &nvsRec : NULL, &s->cur)) {
    system_health_blob_encode(&s->cur, &s->nvs);
    s->nvsHas = true;
    s->nvsWrites++;
  }
}

static system_health_record_t sim_nvs(const sim_t* s) {
  system_health_record_t r;
  TEST_ASSERT_TRUE(system_health_blob_decode(&s->nvs, sizeof(s->nvs), &r));
  return r;
}

void test_transient_read_error_never_overwrites_good_nvs(void) {
  static sim_t s;
  sim_init(&s);
  system_health_record_t good = rec_with(50, 1);
  good.crashCount = 7;
  system_health_blob_encode(&good, &s.nvs);
  s.nvsHas = true;

  sim_boot(&s, SYSTEM_RESET_POWERON, true);  // NVS read fails, mirror garbage
  TEST_ASSERT_EQUAL_UINT32(1, s.cur.bootCount);  // fresh this boot
  TEST_ASSERT_EQUAL(0, s.nvsWrites);
  TEST_ASSERT_EQUAL_UINT32(50, sim_nvs(&s).bootCount);  // good copy intact
  TEST_ASSERT_EQUAL_UINT32(7, sim_nvs(&s).crashCount);

  sim_boot(&s, SYSTEM_RESET_SW, false);  // read works again: NVS (50) beats mirror (1)
  TEST_ASSERT_EQUAL_UINT32(51, s.cur.bootCount);
  TEST_ASSERT_EQUAL_UINT32(7, s.cur.crashCount);
}

void test_crash_loop_bounded_writes_and_threshold_persisted(void) {
  static sim_t s;
  sim_init(&s);
  sim_boot(&s, SYSTEM_RESET_POWERON, false);  // fresh: written
  TEST_ASSERT_EQUAL(1, s.nvsWrites);
  for (int i = 1; i <= 100; i++) {
    sim_boot(&s, SYSTEM_RESET_PANIC, false);
    if (i == (int)SYSTEM_SAFE_MODE_CRASH_STREAK) {
      TEST_ASSERT_TRUE(s.dec.safeMode);
      TEST_ASSERT_EQUAL(SYSTEM_SAFE_MODE_CRASH_STREAK, sim_nvs(&s).crashStreak);  // persisted at once
    }
  }
  TEST_ASSERT_EQUAL_UINT32(101, s.cur.bootCount);
  // 1 fresh + 5 streak steps + one per 16 boots
  int bound = 1 + (int)SYSTEM_HEALTH_NVS_STREAK_CAP + 100 / (int)SYSTEM_HEALTH_NVS_MAX_LAG_BOOTS + 1;
  TEST_ASSERT_TRUE(s.nvsWrites <= bound);
  TEST_ASSERT_TRUE(s.nvsWrites >= 1 + (int)SYSTEM_HEALTH_NVS_STREAK_CAP);
  // NVS never more than the lag behind the mirror
  TEST_ASSERT_TRUE(s.cur.bootCount - sim_nvs(&s).bootCount < SYSTEM_HEALTH_NVS_MAX_LAG_BOOTS);

  TEST_ASSERT_TRUE(s.dec.configDefaults);
  TEST_ASSERT_EQUAL_UINT8(1, sim_nvs(&s).defaultsBoot);  // persisted when entering defaults

  // Power lost: NVS alone says "defaults boot, streak >= 5": the power-on
  // boot is one normal attempt with the streak lowered to 3 (ADR 0022, a
  // non-crash reset after a defaults boot), persisted at once; the next crash
  // is safe mode with the files, the one after defaults again.
  int before = s.nvsWrites;
  sim_boot(&s, SYSTEM_RESET_POWERON, false);
  TEST_ASSERT_FALSE(s.dec.safeMode);
  TEST_ASSERT_TRUE(s.dec.streakLowered);
  TEST_ASSERT_EQUAL(before + 1, s.nvsWrites);
  TEST_ASSERT_EQUAL_UINT8(3, sim_nvs(&s).crashStreak);
  TEST_ASSERT_EQUAL_UINT8(0, sim_nvs(&s).defaultsBoot);
  sim_boot(&s, SYSTEM_RESET_PANIC, false);
  TEST_ASSERT_TRUE(s.dec.safeMode);
  TEST_ASSERT_FALSE(s.dec.configDefaults);
  sim_boot(&s, SYSTEM_RESET_PANIC, false);
  TEST_ASSERT_TRUE(s.dec.configDefaults);
}

// ADR 0022 persistence: a crash loop without power loss reaches defaults at
// the 5th crash from the RTC mirror alone, even if NVS cannot be read (and is
// therefore never written) in any of those boots.
void test_defaults_reached_from_mirror_alone_with_nvs_unreadable(void) {
  static sim_t s;
  sim_init(&s);
  sim_boot(&s, SYSTEM_RESET_POWERON, true);
  for (int i = 1; i <= 5; i++) {
    sim_boot(&s, SYSTEM_RESET_PANIC, true);
    TEST_ASSERT_EQUAL(i >= 3, s.dec.safeMode);
    TEST_ASSERT_EQUAL(i >= 5, s.dec.configDefaults);
  }
  TEST_ASSERT_EQUAL(0, s.nvsWrites);
}

// Power loss at every point of the loop. The power-on boot is a normal
// attempt and counts nothing; after a defaults boot it lowers the streak to 3
// (two crashes back to defaults, like any restart from defaults). Worst case:
// the NVS write of the last counted crash was cut off (NVS keeps the previous
// blob, writes are atomic): one crash more before defaults is reached, never
// more than two crashes after defaults was reached.
static int crashes_to_defaults(sim_t* s) {
  for (int n = 1; n <= 10; n++) {
    sim_boot(s, SYSTEM_RESET_PANIC, false);
    if (s->dec.configDefaults) return n;
  }
  return 99;
}

void test_power_loss_mid_loop_worst_case(void) {
  static sim_t s;
  static sim_t lost;
  for (int k = 0; k <= 7; k++) {  // power lost after k counted crashes
    sim_init(&s);
    sim_boot(&s, SYSTEM_RESET_POWERON, false);
    for (int i = 0; i < k; i++) sim_boot(&s, SYSTEM_RESET_PANIC, false);
    // (a) power lost after the last write completed
    // A defaults boot needs a crash of a safe-mode boot, and the power-on
    // boot is a normal one: at least 2 crashes.
    int expect = k >= 3 ? 2 : 5 - k;
    lost = s;
    sim_boot(&lost, SYSTEM_RESET_POWERON, false);
    TEST_ASSERT_FALSE(lost.dec.safeMode);  // normal attempt with the files
    TEST_ASSERT_EQUAL(k >= 5, lost.dec.streakLowered);
    TEST_ASSERT_EQUAL_MESSAGE(expect, crashes_to_defaults(&lost), "power loss after the write");

    // (b) power lost during the last boot's NVS write: NVS holds the blob of
    // the boot before (streak k - 1, not a defaults boot)
    if (k >= 1 && k <= 5) {
      lost = s;
      system_health_record_t r = sim_nvs(&lost);
      r.crashStreak = (uint8_t)(k - 1);
      r.defaultsBoot = 0;
      system_health_blob_encode(&r, &lost.nvs);
      sim_boot(&lost, SYSTEM_RESET_POWERON, false);
      int expectCut = k >= 4 ? 2 : 6 - k;  // at most one more than (a)
      TEST_ASSERT_EQUAL_MESSAGE(expectCut, crashes_to_defaults(&lost), "power loss during the write");
      TEST_ASSERT_TRUE(expectCut <= expect + 1);
    }
  }
}

// ------------------------------------------------------------ defaults boot (ADR 0022)

typedef struct {
  system_reset_reason_t reason;
  system_restart_cause_t cause;  // NONE: no note
  bool crash;
} reset_kind_t;

static const reset_kind_t kResetKinds[] = {
    {SYSTEM_RESET_PANIC, SYSTEM_RESTART_NONE, true},
    {SYSTEM_RESET_INT_WDT, SYSTEM_RESTART_NONE, true},
    {SYSTEM_RESET_TASK_WDT, SYSTEM_RESTART_NONE, true},
    {SYSTEM_RESET_WDT, SYSTEM_RESTART_NONE, true},
    {SYSTEM_RESET_PANIC, SYSTEM_RESTART_PLANNED, true},  // panic during a planned restart
    {SYSTEM_RESET_SW, SYSTEM_RESTART_HEALTH_WATCHDOG, true},
    {SYSTEM_RESET_SW, SYSTEM_RESTART_BOOT_OOM, true},
    {SYSTEM_RESET_POWERON, SYSTEM_RESTART_NONE, false},
    {SYSTEM_RESET_EXT, SYSTEM_RESTART_NONE, false},
    {SYSTEM_RESET_BROWNOUT, SYSTEM_RESTART_NONE, false},
    {SYSTEM_RESET_SW, SYSTEM_RESTART_PLANNED, false},           // portal save
    {SYSTEM_RESET_SW, SYSTEM_RESTART_SAFE_MODE_RETRY, false},   // hourly retry
    {SYSTEM_RESET_SW, SYSTEM_RESTART_USER_NORMAL_BOOT, false},  // "Restart normally"
    {SYSTEM_RESET_WDT, SYSTEM_RESTART_PLANNED, false},          // restart recovered (ISS-047)
    {SYSTEM_RESET_SW, SYSTEM_RESTART_NONE, false},              // other
    {SYSTEM_RESET_UNKNOWN, SYSTEM_RESTART_NONE, false},
    {SYSTEM_RESET_DEEPSLEEP, SYSTEM_RESTART_NONE, false},
    {SYSTEM_RESET_SDIO, SYSTEM_RESTART_NONE, false},
};

// prev streak 0..7 x mode of the previous boot (normal, safe mode with the
// files, defaults) x every reset kind. (Combinations such as "safe mode at
// streak 0" do not occur in practice; they show that defaults needs both
// conditions and that a streak is only ever lowered, never raised.)
void test_decision_matrix_streak_0_to_7_by_reset_kind(void) {
  static const char* kModes[] = {"normal", "safe", "defaults"};
  char msg[128];
  for (uint8_t mode = 0; mode <= 2; mode++) {
    for (uint8_t prev = 0; prev <= 7; prev++) {
      for (size_t k = 0; k < sizeof(kResetKinds) / sizeof(kResetKinds[0]); k++) {
        const reset_kind_t* rk = &kResetKinds[k];
        setUp();
        gRec.crashStreak = prev;
        gRec.lastBootSafe = (mode >= 1) ? 1 : 0;
        gRec.defaultsBoot = (mode == 2) ? 1 : 0;
        boot(rk->reason, rk->cause, rk->cause == SYSTEM_RESTART_NONE ? NULL : "x");
        snprintf(msg, sizeof(msg), "prev streak %u, prev boot %s, reset %s, note %s", (unsigned)prev,
                 kModes[mode], system_reset_reason_name(rk->reason), system_restart_cause_name(rk->cause));

        bool brownout = (rk->reason == SYSTEM_RESET_BROWNOUT);
        bool lower = !rk->crash && !brownout && mode == 2 && prev > 3;
        uint8_t streak = rk->crash ? (uint8_t)(prev + 1) : (lower ? 3 : prev);
        bool safe = rk->crash && streak >= 3;
        bool defaults = rk->crash && streak >= 5 && mode >= 1;  // crashed boot ran in safe mode
        TEST_ASSERT_EQUAL_MESSAGE(rk->crash, gDec.resetClass == SYSTEM_RESET_CLASS_CRASH, msg);
        TEST_ASSERT_EQUAL_UINT8_MESSAGE(streak, gRec.crashStreak, msg);
        TEST_ASSERT_EQUAL_MESSAGE(lower, gDec.streakLowered, msg);
        TEST_ASSERT_EQUAL_MESSAGE(safe, gDec.safeMode, msg);
        TEST_ASSERT_EQUAL_MESSAGE(defaults, gDec.configDefaults, msg);
        TEST_ASSERT_EQUAL_UINT8_MESSAGE(defaults ? 1 : 0, gRec.defaultsBoot, msg);
        TEST_ASSERT_EQUAL_UINT8_MESSAGE(safe ? 1 : 0, gRec.lastBootSafe, msg);
      }
    }
  }
}

// Review must-fix: a config that only crashes a FIELD step (normal boots
// only; safe mode is stable) must never reach defaults through the hourly
// retry, whatever the streak.
void test_field_only_crash_with_hourly_retry_never_defaults(void) {
  crash();
  crash();
  crash();
  TEST_ASSERT_TRUE(gDec.safeMode);
  for (int i = 0; i < 20; i++) {
    boot(SYSTEM_RESET_SW, SYSTEM_RESTART_SAFE_MODE_RETRY, NULL);  // safe mode ran stable for 60 min
    TEST_ASSERT_FALSE(gDec.safeMode);
    TEST_ASSERT_FALSE(gDec.streakLowered);
    crash();  // the FIELD step crashes the normal attempt
    TEST_ASSERT_TRUE(gDec.safeMode);
    TEST_ASSERT_FALSE_MESSAGE(gDec.configDefaults, "FIELD-only crash reached defaults");
  }
  TEST_ASSERT_EQUAL_UINT8(23, gRec.crashStreak);
}

// A config that crashes a RECOVERY step crashes every boot: defaults at 5.
void test_recovery_crash_every_boot_defaults_at_five(void) {
  for (int i = 1; i <= 4; i++) {
    crash();
    TEST_ASSERT_FALSE(gDec.configDefaults);
    TEST_ASSERT_EQUAL(i >= 3, gDec.safeMode);
  }
  crash();  // boot 4 ran in safe mode and crashed
  TEST_ASSERT_TRUE(gDec.configDefaults);
}

// A safe-mode boot that crashes once at a high streak (after FIELD-only
// retries) goes to defaults at that crash: it crashed in safe mode.
void test_high_streak_then_crash_in_safe_mode_gives_defaults(void) {
  for (int i = 0; i < 3; i++) crash();
  boot(SYSTEM_RESET_SW, SYSTEM_RESTART_SAFE_MODE_RETRY, NULL);
  crash();  // 4, normal boot crashed: safe mode with the files
  boot(SYSTEM_RESET_SW, SYSTEM_RESTART_SAFE_MODE_RETRY, NULL);
  crash();  // 5, normal boot crashed: still files
  TEST_ASSERT_FALSE(gDec.configDefaults);
  crash();  // 6, the safe-mode boot crashed (e.g. a RECOVERY step)
  TEST_ASSERT_TRUE(gDec.configDefaults);
}

// Minor review fix: a brownout after a defaults boot keeps the streak.
void test_brownout_after_defaults_keeps_streak(void) {
  for (int i = 0; i < 5; i++) crash();
  TEST_ASSERT_TRUE(gDec.configDefaults);
  boot(SYSTEM_RESET_BROWNOUT, SYSTEM_RESTART_NONE, NULL);
  TEST_ASSERT_FALSE(gDec.safeMode);
  TEST_ASSERT_FALSE(gDec.streakLowered);
  TEST_ASSERT_EQUAL_UINT8(5, gRec.crashStreak);
  TEST_ASSERT_EQUAL_UINT8(0, gRec.defaultsBoot);
  TEST_ASSERT_EQUAL_UINT8(0, gRec.lastBootSafe);
  crash();  // the brownout boot (normal) crashed: safe mode with the files
  TEST_ASSERT_TRUE(gDec.safeMode);
  TEST_ASSERT_FALSE(gDec.configDefaults);
  crash();  // crashed in safe mode: defaults
  TEST_ASSERT_TRUE(gDec.configDefaults);
}

void test_defaults_threshold_is_five(void) {
  TEST_ASSERT_EQUAL(5, SYSTEM_DEFAULTS_BOOT_CRASH_STREAK);
  TEST_ASSERT_EQUAL(3, SYSTEM_SAFE_MODE_CRASH_STREAK);
  for (int i = 1; i <= 4; i++) {
    crash();
    TEST_ASSERT_FALSE(gDec.configDefaults);
  }
  crash();
  TEST_ASSERT_TRUE(gDec.safeMode);
  TEST_ASSERT_TRUE(gDec.configDefaults);
  TEST_ASSERT_EQUAL_STRING("5 crashes in a row, last: panic", gDec.reason);  // safe-mode reason unchanged
}

// Portal save / hourly retry / "Restart normally" / power from a defaults
// boot: one normal attempt with the files and the streak lowered to 3; a
// still-crashing config is in safe mode with the files after one crash and
// back on defaults after two (ADR 0022); a good one becomes stable.
static void check_restart_from_defaults(system_reset_reason_t reason, system_restart_cause_t cause) {
  const char* name = system_restart_cause_name(cause);
  setUp();
  for (int i = 0; i < 6; i++) crash();
  TEST_ASSERT_TRUE_MESSAGE(gDec.configDefaults, name);
  TEST_ASSERT_EQUAL_UINT8(1, gRec.defaultsBoot);

  boot(reason, cause, cause == SYSTEM_RESTART_NONE ? NULL : "portal save");
  TEST_ASSERT_FALSE_MESSAGE(gDec.safeMode, name);
  TEST_ASSERT_TRUE_MESSAGE(gDec.streakLowered, name);
  TEST_ASSERT_EQUAL_UINT8_MESSAGE(3, gRec.crashStreak, name);
  TEST_ASSERT_EQUAL_UINT8(0, gRec.defaultsBoot);

  crash();  // still crashing: safe mode with the files
  TEST_ASSERT_TRUE_MESSAGE(gDec.safeMode, name);
  TEST_ASSERT_FALSE_MESSAGE(gDec.configDefaults, name);
  TEST_ASSERT_EQUAL_UINT8(4, gRec.crashStreak);

  crash();  // the second crash (in safe mode): defaults again
  TEST_ASSERT_TRUE_MESSAGE(gDec.configDefaults, name);
  TEST_ASSERT_EQUAL_UINT8(5, gRec.crashStreak);
}

void test_restart_from_defaults_two_crashes_back_to_defaults(void) {
  check_restart_from_defaults(SYSTEM_RESET_SW, SYSTEM_RESTART_PLANNED);
  check_restart_from_defaults(SYSTEM_RESET_SW, SYSTEM_RESTART_SAFE_MODE_RETRY);
  check_restart_from_defaults(SYSTEM_RESET_SW, SYSTEM_RESTART_USER_NORMAL_BOOT);
  check_restart_from_defaults(SYSTEM_RESET_WDT, SYSTEM_RESTART_PLANNED);  // recovered restart
  check_restart_from_defaults(SYSTEM_RESET_POWERON, SYSTEM_RESTART_NONE);
  check_restart_from_defaults(SYSTEM_RESET_EXT, SYSTEM_RESTART_NONE);
  check_restart_from_defaults(SYSTEM_RESET_SW, SYSTEM_RESTART_NONE);  // other
}

void test_repaired_config_after_defaults_becomes_stable(void) {
  for (int i = 0; i < 5; i++) crash();
  boot(SYSTEM_RESET_SW, SYSTEM_RESTART_PLANNED, "portal save");
  TEST_ASSERT_EQUAL_UINT8(3, gRec.crashStreak);
  TEST_ASSERT_TRUE(system_health_mark_stable(&gRec));  // repaired: stable after 10 min
  TEST_ASSERT_EQUAL_UINT8(0, gRec.crashStreak);
  crash();
  TEST_ASSERT_FALSE(gDec.safeMode);
  TEST_ASSERT_FALSE(gDec.configDefaults);
}

void test_defaults_reason_text(void) {
  char buf[SYSTEM_HEALTH_DEFAULTS_REASON_LEN];
  system_health_defaults_reason(5, buf, sizeof(buf));
  TEST_ASSERT_EQUAL_STRING(
      "5 crashes in a row, also in safe mode: configuration files ignored, built-in defaults", buf);
  system_health_defaults_reason(255, buf, sizeof(buf));  // worst case fits
  TEST_ASSERT_EQUAL_STRING(
      "255 crashes in a row, also in safe mode: configuration files ignored, built-in defaults", buf);
  char small[8];
  system_health_defaults_reason(5, small, sizeof(small));
  TEST_ASSERT_EQUAL_STRING("5 crash", small);
  system_health_defaults_reason(5, NULL, 10);  // no-op
  system_health_defaults_reason(5, buf, 0);    // no-op
}

// Wear (ADR 0012 bound kept with ADR 0022): crashes alternating with
// brownouts and safe-mode / defaults boots must not write NVS at boot rate.
void test_crash_brownout_alternation_bounded_writes(void) {
  static sim_t s;
  sim_init(&s);
  sim_boot(&s, SYSTEM_RESET_POWERON, false);
  for (int i = 0; i < 100; i++) {
    sim_boot(&s, SYSTEM_RESET_PANIC, false);
    sim_boot(&s, SYSTEM_RESET_PANIC, false);
    sim_boot(&s, SYSTEM_RESET_BROWNOUT, false);
  }
  // 1 fresh + 5 streak steps + one per 16 boots (300 boots)
  TEST_ASSERT_TRUE(s.nvsWrites <= 1 + (int)SYSTEM_HEALTH_NVS_STREAK_CAP + 300 / (int)SYSTEM_HEALTH_NVS_MAX_LAG_BOOTS + 1);
}

// The NVS defaults flag only changes the streak number after a power cycle,
// not the mode sequence: with or without it, two crashes to defaults.
void test_power_cycle_defaults_flag_lost_same_modes(void) {
  for (uint8_t flag = 0; flag <= 1; flag++) {
    static sim_t s;
    sim_init(&s);
    system_health_record_t r = rec_with(40, 7);
    r.defaultsBoot = flag;
    r.lastBootSafe = flag;
    system_health_blob_encode(&r, &s.nvs);
    s.nvsHas = true;
    sim_boot(&s, SYSTEM_RESET_POWERON, false);
    TEST_ASSERT_FALSE(s.dec.safeMode);
    TEST_ASSERT_EQUAL(flag == 1, s.dec.streakLowered);
    sim_boot(&s, SYSTEM_RESET_PANIC, false);
    TEST_ASSERT_TRUE(s.dec.safeMode);
    TEST_ASSERT_FALSE(s.dec.configDefaults);
    sim_boot(&s, SYSTEM_RESET_PANIC, false);
    TEST_ASSERT_TRUE(s.dec.configDefaults);
  }
}

void test_brownout_loop_bounded_writes(void) {
  static sim_t s;
  sim_init(&s);
  sim_boot(&s, SYSTEM_RESET_POWERON, false);
  for (int i = 0; i < 100; i++) sim_boot(&s, SYSTEM_RESET_BROWNOUT, false);
  TEST_ASSERT_EQUAL_UINT32(100, s.cur.brownoutCount);
  TEST_ASSERT_TRUE(s.nvsWrites <= 1 + 100 / (int)SYSTEM_HEALTH_NVS_MAX_LAG_BOOTS + 1);
}

void test_planned_reboot_loop_bounded_writes(void) {
  static sim_t s;
  sim_init(&s);
  for (int i = 0; i < 100; i++) {
    sim_boot(&s, i == 0 ? SYSTEM_RESET_POWERON : SYSTEM_RESET_SW, false);
  }
  TEST_ASSERT_TRUE(s.nvsWrites <= 1 + 100 / (int)SYSTEM_HEALTH_NVS_MAX_LAG_BOOTS + 1);
}

void test_streak_steps_below_threshold_each_persisted(void) {
  static sim_t s;
  sim_init(&s);
  sim_boot(&s, SYSTEM_RESET_POWERON, false);
  for (uint8_t i = 1; i <= SYSTEM_SAFE_MODE_CRASH_STREAK; i++) {
    sim_boot(&s, SYSTEM_RESET_PANIC, false);
    TEST_ASSERT_EQUAL(i, sim_nvs(&s).crashStreak);
  }
}

// ISS-042 / ADR 0022: the defaults-boot streak must survive a power loss, so
// every step up to SYSTEM_DEFAULTS_BOOT_CRASH_STREAK is written to NVS at once.
void test_streak_up_to_defaults_threshold_each_persisted(void) {
  static sim_t s;
  sim_init(&s);
  sim_boot(&s, SYSTEM_RESET_POWERON, false);
  for (uint8_t i = 1; i <= 5; i++) {
    sim_boot(&s, SYSTEM_RESET_PANIC, false);
    TEST_ASSERT_EQUAL_MESSAGE(i, sim_nvs(&s).crashStreak, "streak step not in NVS");
  }
  // above 5: only the lag rule (NVS keeps 5)
  int writes = s.nvsWrites;
  sim_boot(&s, SYSTEM_RESET_PANIC, false);
  TEST_ASSERT_EQUAL(writes, s.nvsWrites);
  TEST_ASSERT_EQUAL(5, sim_nvs(&s).crashStreak);
}

void test_stable_clear_persisted(void) {
  system_health_record_t nvs = rec_with(10, 5);
  system_health_record_t rec = nvs;
  TEST_ASSERT_TRUE(system_health_mark_stable(&rec));
  TEST_ASSERT_TRUE(system_health_nvs_write_needed(SYSTEM_HEALTH_NVS_READ_OK, &nvs, &rec));
  // NVS unreadable at boot: the clear stays in the mirror only
  TEST_ASSERT_FALSE(system_health_nvs_write_needed(SYSTEM_HEALTH_NVS_READ_ERROR, &nvs, &rec));
}

// ------------------------------------------------------------ tick

void test_stable_and_retry_boundaries(void) {
  TEST_ASSERT_FALSE(system_health_stable_due(SYSTEM_STABLE_UPTIME_MS - 1));
  TEST_ASSERT_TRUE(system_health_stable_due(SYSTEM_STABLE_UPTIME_MS));
  TEST_ASSERT_EQUAL_UINT64(600000ULL, SYSTEM_STABLE_UPTIME_MS);
  TEST_ASSERT_FALSE(system_health_retry_due(SYSTEM_SAFE_MODE_RETRY_MS - 1));
  TEST_ASSERT_TRUE(system_health_retry_due(SYSTEM_SAFE_MODE_RETRY_MS));
  TEST_ASSERT_EQUAL_UINT64(3600000ULL, SYSTEM_SAFE_MODE_RETRY_MS);
}

void test_tick_action(void) {
  // normal mode
  TEST_ASSERT_EQUAL(SYSTEM_HEALTH_TICK_NONE, system_health_tick_action(false, false, 0));
  TEST_ASSERT_EQUAL(SYSTEM_HEALTH_TICK_NONE, system_health_tick_action(false, false, SYSTEM_STABLE_UPTIME_MS - 1));
  TEST_ASSERT_EQUAL(SYSTEM_HEALTH_TICK_MARK_STABLE, system_health_tick_action(false, false, SYSTEM_STABLE_UPTIME_MS));
  TEST_ASSERT_EQUAL(SYSTEM_HEALTH_TICK_NONE, system_health_tick_action(false, true, SYSTEM_STABLE_UPTIME_MS));
  TEST_ASSERT_EQUAL(SYSTEM_HEALTH_TICK_NONE, system_health_tick_action(false, true, SYSTEM_SAFE_MODE_RETRY_MS * 10));
  // safe mode: never stable, retry after 60 min
  TEST_ASSERT_EQUAL(SYSTEM_HEALTH_TICK_NONE, system_health_tick_action(true, false, SYSTEM_STABLE_UPTIME_MS));
  TEST_ASSERT_EQUAL(SYSTEM_HEALTH_TICK_NONE, system_health_tick_action(true, false, SYSTEM_SAFE_MODE_RETRY_MS - 1));
  TEST_ASSERT_EQUAL(SYSTEM_HEALTH_TICK_RETRY, system_health_tick_action(true, false, SYSTEM_SAFE_MODE_RETRY_MS));
  TEST_ASSERT_EQUAL(SYSTEM_HEALTH_TICK_RETRY, system_health_tick_action(true, true, SYSTEM_SAFE_MODE_RETRY_MS));
}

// ------------------------------------------------------------ concurrent restarts

void test_cause_is_crash(void) {
  TEST_ASSERT_TRUE(system_health_cause_is_crash(SYSTEM_RESTART_HEALTH_WATCHDOG));
  TEST_ASSERT_TRUE(system_health_cause_is_crash(SYSTEM_RESTART_BOOT_OOM));
  TEST_ASSERT_FALSE(system_health_cause_is_crash(SYSTEM_RESTART_NONE));
  TEST_ASSERT_FALSE(system_health_cause_is_crash(SYSTEM_RESTART_PLANNED));
  TEST_ASSERT_FALSE(system_health_cause_is_crash(SYSTEM_RESTART_SAFE_MODE_RETRY));
  TEST_ASSERT_FALSE(system_health_cause_is_crash(SYSTEM_RESTART_USER_NORMAL_BOOT));
  TEST_ASSERT_FALSE(system_health_cause_is_crash(SYSTEM_RESTART_CAUSE_COUNT));
  TEST_ASSERT_FALSE(system_health_cause_is_crash((system_restart_cause_t)200));
  // Same rule as the classification of a software reset with that note.
  for (int c = 0; c < (int)SYSTEM_RESTART_CAUSE_COUNT; c++) {
    bool crash = system_health_classify(SYSTEM_RESET_SW, (system_restart_cause_t)c) == SYSTEM_RESET_CLASS_CRASH;
    TEST_ASSERT_EQUAL(crash, system_health_cause_is_crash((system_restart_cause_t)c));
  }
}

void test_cause_is_planned(void) {
  TEST_ASSERT_TRUE(system_health_cause_is_planned(SYSTEM_RESTART_PLANNED));
  TEST_ASSERT_TRUE(system_health_cause_is_planned(SYSTEM_RESTART_SAFE_MODE_RETRY));
  TEST_ASSERT_TRUE(system_health_cause_is_planned(SYSTEM_RESTART_USER_NORMAL_BOOT));
  TEST_ASSERT_FALSE(system_health_cause_is_planned(SYSTEM_RESTART_NONE));
  TEST_ASSERT_FALSE(system_health_cause_is_planned(SYSTEM_RESTART_HEALTH_WATCHDOG));
  TEST_ASSERT_FALSE(system_health_cause_is_planned(SYSTEM_RESTART_BOOT_OOM));
  TEST_ASSERT_FALSE(system_health_cause_is_planned(SYSTEM_RESTART_CAUSE_COUNT));
  TEST_ASSERT_FALSE(system_health_cause_is_planned((system_restart_cause_t)200));
  // Same rule as the classification of a software reset with that note.
  for (int c = 0; c < (int)SYSTEM_RESTART_CAUSE_COUNT; c++) {
    bool planned = system_health_classify(SYSTEM_RESET_SW, (system_restart_cause_t)c) == SYSTEM_RESET_CLASS_PLANNED;
    TEST_ASSERT_EQUAL(planned, system_health_cause_is_planned((system_restart_cause_t)c));
  }
}

void test_restart_note_first_caller_always_writes(void) {
  for (int c = 0; c < (int)SYSTEM_RESTART_CAUSE_COUNT; c++) {
    TEST_ASSERT_TRUE(system_health_restart_note_replace(false, SYSTEM_RESTART_NONE, (system_restart_cause_t)c));
    // whatever an earlier boot / the breadcrumb left in the note
    TEST_ASSERT_TRUE(system_health_restart_note_replace(false, SYSTEM_RESTART_HEALTH_WATCHDOG, (system_restart_cause_t)c));
  }
}

void test_restart_note_second_non_crash_keeps_first(void) {
  // web reboot timer second: the note of the first caller stays
  TEST_ASSERT_FALSE(system_health_restart_note_replace(true, SYSTEM_RESTART_HEALTH_WATCHDOG, SYSTEM_RESTART_PLANNED));
  TEST_ASSERT_FALSE(system_health_restart_note_replace(true, SYSTEM_RESTART_BOOT_OOM, SYSTEM_RESTART_USER_NORMAL_BOOT));
  TEST_ASSERT_FALSE(system_health_restart_note_replace(true, SYSTEM_RESTART_PLANNED, SYSTEM_RESTART_SAFE_MODE_RETRY));
  TEST_ASSERT_FALSE(system_health_restart_note_replace(true, SYSTEM_RESTART_SAFE_MODE_RETRY, SYSTEM_RESTART_PLANNED));
}

void test_restart_note_crash_replaces_planned(void) {
  // monitor second: the crash must not be recorded as planned
  TEST_ASSERT_TRUE(system_health_restart_note_replace(true, SYSTEM_RESTART_PLANNED, SYSTEM_RESTART_HEALTH_WATCHDOG));
  TEST_ASSERT_TRUE(system_health_restart_note_replace(true, SYSTEM_RESTART_USER_NORMAL_BOOT, SYSTEM_RESTART_HEALTH_WATCHDOG));
  TEST_ASSERT_TRUE(system_health_restart_note_replace(true, SYSTEM_RESTART_SAFE_MODE_RETRY, SYSTEM_RESTART_BOOT_OOM));
}

void test_restart_note_first_crash_wins_over_second_crash(void) {
  TEST_ASSERT_FALSE(system_health_restart_note_replace(true, SYSTEM_RESTART_HEALTH_WATCHDOG, SYSTEM_RESTART_HEALTH_WATCHDOG));
  TEST_ASSERT_FALSE(system_health_restart_note_replace(true, SYSTEM_RESTART_HEALTH_WATCHDOG, SYSTEM_RESTART_BOOT_OOM));
  TEST_ASSERT_FALSE(system_health_restart_note_replace(true, SYSTEM_RESTART_BOOT_OOM, SYSTEM_RESTART_HEALTH_WATCHDOG));
}

void test_restart_note_out_of_range_incoming_never_replaces(void) {
  TEST_ASSERT_FALSE(system_health_restart_note_replace(true, SYSTEM_RESTART_PLANNED, SYSTEM_RESTART_CAUSE_COUNT));
  TEST_ASSERT_FALSE(system_health_restart_note_replace(true, SYSTEM_RESTART_PLANNED, (system_restart_cause_t)200));
}

// The race from the review: planned first, watchdog second. The note that
// survives must classify the next boot as a crash and count it in the streak.
void test_restart_race_planned_then_watchdog_counts_as_crash(void) {
  system_health_note_t raw;
  system_health_note_make(&raw, SYSTEM_RESTART_PLANNED, "web", 100u);
  if (system_health_restart_note_replace(true, SYSTEM_RESTART_PLANNED, SYSTEM_RESTART_HEALTH_WATCHDOG)) {
    system_health_note_make(&raw, SYSTEM_RESTART_HEALTH_WATCHDOG, "acquisition", 100u);
  }
  system_health_note_info_t info;
  system_health_note_read(&raw, &info);
  system_health_on_boot(&gRec, SYSTEM_RESET_SW, &info, &gRec, &gDec);
  TEST_ASSERT_EQUAL(SYSTEM_RESET_CLASS_CRASH, gDec.resetClass);
  TEST_ASSERT_EQUAL_UINT8(1, gRec.crashStreak);
  TEST_ASSERT_EQUAL_STRING("acquisition", gRec.lastCrash.detail);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_cause_is_crash);
  RUN_TEST(test_cause_is_planned);
  RUN_TEST(test_restart_note_first_caller_always_writes);
  RUN_TEST(test_restart_note_second_non_crash_keeps_first);
  RUN_TEST(test_restart_note_crash_replaces_planned);
  RUN_TEST(test_restart_note_first_crash_wins_over_second_crash);
  RUN_TEST(test_restart_note_out_of_range_incoming_never_replaces);
  RUN_TEST(test_restart_race_planned_then_watchdog_counts_as_crash);
  RUN_TEST(test_crc32_check_value);
  RUN_TEST(test_reset_reason_names);
  RUN_TEST(test_restart_cause_names);
  RUN_TEST(test_class_and_source_names);
  RUN_TEST(test_note_roundtrip);
  RUN_TEST(test_note_null_detail_is_empty);
  RUN_TEST(test_note_long_detail_truncated);
  RUN_TEST(test_note_non_printable_detail_replaced);
  RUN_TEST(test_note_cause_out_of_range_stored_as_none);
  RUN_TEST(test_note_garbage_reads_as_no_note);
  RUN_TEST(test_note_wrong_magic_or_crc_rejected);
  RUN_TEST(test_note_cause_out_of_range_with_good_crc_rejected);
  RUN_TEST(test_note_detail_without_nul_with_good_crc_rejected);
  RUN_TEST(test_classify_every_reason_and_cause);
  RUN_TEST(test_classify_without_note);
  RUN_TEST(test_wdt_with_planned_note_is_planned_restart_recovered);
  RUN_TEST(test_wdt_without_planned_note_and_other_crashes_stay_crash);
  RUN_TEST(test_wdt_with_invalid_note_struct_stays_crash);
  RUN_TEST(test_out_of_range_reason_is_unknown_other);
  RUN_TEST(test_sw_with_garbage_note_is_other_not_crash);
  RUN_TEST(test_sw_with_invalid_note_struct_ignores_its_cause);
  RUN_TEST(test_sw_with_breadcrumb_note_is_other);
  RUN_TEST(test_boot_count_increments_every_boot);
  RUN_TEST(test_brownout_not_counted_as_crash_and_keeps_streak);
  RUN_TEST(test_crash_fills_last_crash_from_note);
  RUN_TEST(test_panic_with_breadcrumb_gets_uptime);
  RUN_TEST(test_panic_without_note_uptime_unknown);
  RUN_TEST(test_non_crash_keeps_last_crash);
  RUN_TEST(test_counters_saturate);
  RUN_TEST(test_streak_counts_and_saturates_at_255);
  RUN_TEST(test_prev_and_next_may_differ);
  RUN_TEST(test_null_arguments_are_no_ops);
  RUN_TEST(test_threshold_is_three_crashes_in_a_row);
  RUN_TEST(test_reason_text_names_streak_and_last_crash);
  RUN_TEST(test_reason_text_worst_case_fits);
  RUN_TEST(test_one_normal_attempt_after_non_crash_resets);
  RUN_TEST(test_stable_resets_streak_then_three_new_crashes_needed);
  RUN_TEST(test_mark_stable_with_zero_streak_needs_no_write);
  RUN_TEST(test_every_crash_kind_counts_toward_safe_mode);
  RUN_TEST(test_safe_mode_boot_that_crashes_stays_in_safe_mode);
  RUN_TEST(test_describe_crash_kinds);
  RUN_TEST(test_describe_truncates_to_buffer);
  RUN_TEST(test_blob_roundtrip);
  RUN_TEST(test_blob_unaligned_source_decodes);
  RUN_TEST(test_blob_version_mismatch_rejected);
  RUN_TEST(test_blob_size_or_magic_mismatch_rejected);
  RUN_TEST(test_blob_corrupt_crc_or_length_rejected);
  RUN_TEST(test_blob_decode_sanitises_fields_with_good_crc);
  RUN_TEST(test_blob_defaults_flag_roundtrip_and_sanitised);
  RUN_TEST(test_select_nvs_only_rtc_only_none);
  RUN_TEST(test_select_newer_mirror_wins);
  RUN_TEST(test_select_tie_goes_to_mirror);
  RUN_TEST(test_crash_loop_detected_from_mirror_alone);
  RUN_TEST(test_nvs_write_policy_rules);
  RUN_TEST(test_transient_read_error_never_overwrites_good_nvs);
  RUN_TEST(test_crash_loop_bounded_writes_and_threshold_persisted);
  RUN_TEST(test_brownout_loop_bounded_writes);
  RUN_TEST(test_crash_brownout_alternation_bounded_writes);
  RUN_TEST(test_power_cycle_defaults_flag_lost_same_modes);
  RUN_TEST(test_planned_reboot_loop_bounded_writes);
  RUN_TEST(test_streak_steps_below_threshold_each_persisted);
  RUN_TEST(test_streak_up_to_defaults_threshold_each_persisted);
  RUN_TEST(test_defaults_reached_from_mirror_alone_with_nvs_unreadable);
  RUN_TEST(test_power_loss_mid_loop_worst_case);
  RUN_TEST(test_decision_matrix_streak_0_to_7_by_reset_kind);
  RUN_TEST(test_defaults_threshold_is_five);
  RUN_TEST(test_field_only_crash_with_hourly_retry_never_defaults);
  RUN_TEST(test_recovery_crash_every_boot_defaults_at_five);
  RUN_TEST(test_high_streak_then_crash_in_safe_mode_gives_defaults);
  RUN_TEST(test_brownout_after_defaults_keeps_streak);
  RUN_TEST(test_restart_from_defaults_two_crashes_back_to_defaults);
  RUN_TEST(test_repaired_config_after_defaults_becomes_stable);
  RUN_TEST(test_defaults_reason_text);
  RUN_TEST(test_stable_clear_persisted);
  RUN_TEST(test_stable_and_retry_boundaries);
  RUN_TEST(test_tick_action);
  return UNITY_END();
}
