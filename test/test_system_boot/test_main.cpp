// Host-side unit tests for the boot sequencing runner (system_boot).
// Run with:  pio test -e native -f test_system_boot

#include <stdio.h>
#include <string.h>
#include <unity.h>

#include "system_boot.h"

// ------------------------------------------------------------ fake steps

#define MAX_CALLS 64

static int gCalls[MAX_CALLS];  // order of calls: fake index per call
static int gCallCount = 0;
static sys_status_t gResult[8]; // what each fake returns

static sys_status_t run_fake(int idx) {
  if (gCallCount < MAX_CALLS) gCalls[gCallCount] = idx;
  gCallCount++;
  return gResult[idx];
}

static sys_status_t fake0(void) { return run_fake(0); }
static sys_status_t fake1(void) { return run_fake(1); }
static sys_status_t fake2(void) { return run_fake(2); }
static sys_status_t fake3(void) { return run_fake(3); }
static sys_status_t fake4(void) { return run_fake(4); }
static sys_status_t fake5(void) { return run_fake(5); }

static int count_calls(int idx) {
  int n = 0;
  for (int i = 0; i < gCallCount && i < MAX_CALLS; i++) {
    if (gCalls[i] == idx) n++;
  }
  return n;
}

// Hook recorder
static int gHookCount = 0;
static const char* gHookName[MAX_CALLS];
static sys_status_t gHookStatus[MAX_CALLS];
static bool gHookSkipped[MAX_CALLS];

static void hook(const boot_step_t* step, sys_status_t status, bool skipped) {
  if (gHookCount < MAX_CALLS) {
    gHookName[gHookCount] = step->name;
    gHookStatus[gHookCount] = status;
    gHookSkipped[gHookCount] = skipped;
  }
  gHookCount++;
}

void setUp(void) {
  system_boot_reset();
  gCallCount = 0;
  gHookCount = 0;
  memset(gCalls, 0, sizeof(gCalls));
  for (int i = 0; i < 8; i++) gResult[i] = SYS_OK;
}
void tearDown(void) {}

// ------------------------------------------------------------ basic order

void test_all_ok_not_degraded_and_every_step_runs_once_in_order(void) {
  const boot_step_t steps[] = {
      {"logger init", BOOT_GROUP_RECOVERY, fake0, {NULL, NULL}},
      {"wifi init", BOOT_GROUP_RECOVERY, fake1, {NULL, NULL}},
      {"wifi start", BOOT_GROUP_RECOVERY, fake2, {"wifi init", NULL}},
      {"modbus init", BOOT_GROUP_FIELD, fake3, {NULL, NULL}},
      {"acq init", BOOT_GROUP_FIELD, fake4, {NULL, NULL}},
      {"acq start", BOOT_GROUP_FIELD, fake5, {"acq init", "modbus init"}},
  };
  bool recoveryFailed = system_boot_run(steps, 6, hook);

  TEST_ASSERT_FALSE(recoveryFailed);
  const system_boot_status_t* s = system_get_boot_status();
  TEST_ASSERT_FALSE(s->degraded);
  TEST_ASSERT_FALSE(s->recoveryFailed);
  TEST_ASSERT_EQUAL(0, s->faultCount);
  TEST_ASSERT_EQUAL(0, s->faultTotal);
  TEST_ASSERT_EQUAL(6, gCallCount);
  for (int i = 0; i < 6; i++) TEST_ASSERT_EQUAL(i, gCalls[i]);
  TEST_ASSERT_EQUAL(6, gHookCount);
  for (int i = 0; i < 6; i++) {
    TEST_ASSERT_EQUAL_STRING(steps[i].name, gHookName[i]);
    TEST_ASSERT_EQUAL(SYS_OK, gHookStatus[i]);
    TEST_ASSERT_FALSE(gHookSkipped[i]);
  }
}

void test_status_pointer_is_stable_and_never_null(void) {
  const system_boot_status_t* a = system_get_boot_status();
  system_boot_reset();
  TEST_ASSERT_NOT_NULL(a);
  TEST_ASSERT_EQUAL_PTR(a, system_get_boot_status());
}

// ------------------------------------------------------------ failures

void test_field_failure_later_steps_still_run_and_fault_recorded(void) {
  gResult[1] = SYS_ERR_FAIL;
  const boot_step_t steps[] = {
      {"web server start", BOOT_GROUP_RECOVERY, fake0, {NULL, NULL}},
      {"modbus init", BOOT_GROUP_FIELD, fake1, {NULL, NULL}},
      {"publisher init", BOOT_GROUP_FIELD, fake2, {NULL, NULL}},
      {"mqtt init", BOOT_GROUP_FIELD, fake3, {NULL, NULL}},
  };
  bool recoveryFailed = system_boot_run(steps, 4, hook);

  TEST_ASSERT_FALSE(recoveryFailed);
  const system_boot_status_t* s = system_get_boot_status();
  TEST_ASSERT_TRUE(s->degraded);
  TEST_ASSERT_FALSE(s->recoveryFailed);
  TEST_ASSERT_EQUAL(4, gCallCount);
  TEST_ASSERT_EQUAL(1, count_calls(2));
  TEST_ASSERT_EQUAL(1, count_calls(3));
  TEST_ASSERT_EQUAL(1, s->faultCount);
  TEST_ASSERT_EQUAL(1, s->faultTotal);
  TEST_ASSERT_EQUAL_STRING("modbus init", s->faults[0].step);
  TEST_ASSERT_EQUAL(SYS_ERR_FAIL, s->faults[0].status);
  TEST_ASSERT_FALSE(s->faults[0].skipped);
  TEST_ASSERT_EQUAL(SYS_ERR_FAIL, gHookStatus[1]);
}

void test_field_out_of_memory_is_recorded_like_any_failure(void) {
  gResult[0] = SYS_ERR_NO_MEMORY;
  const boot_step_t steps[] = {
      {"mqtt init", BOOT_GROUP_FIELD, fake0, {NULL, NULL}},
      {"subscriber init", BOOT_GROUP_FIELD, fake1, {NULL, NULL}},
  };
  TEST_ASSERT_FALSE(system_boot_run(steps, 2, NULL));
  const system_boot_status_t* s = system_get_boot_status();
  TEST_ASSERT_TRUE(s->degraded);
  TEST_ASSERT_FALSE(s->recoveryFailed);
  TEST_ASSERT_EQUAL(SYS_ERR_NO_MEMORY, s->faults[0].status);
  TEST_ASSERT_EQUAL(2, gCallCount);
}

void test_recovery_failure_sets_recovery_failed_and_later_steps_run(void) {
  gResult[0] = SYS_ERR_FAIL;  // e.g. logger init
  const boot_step_t steps[] = {
      {"event init", BOOT_GROUP_RECOVERY, fake0, {NULL, NULL}},
      {"wifi init", BOOT_GROUP_RECOVERY, fake1, {NULL, NULL}},
      {"web server init", BOOT_GROUP_RECOVERY, fake2, {NULL, NULL}},
      {"modbus init", BOOT_GROUP_FIELD, fake3, {NULL, NULL}},
  };
  bool recoveryFailed = system_boot_run(steps, 4, hook);

  TEST_ASSERT_TRUE(recoveryFailed);
  const system_boot_status_t* s = system_get_boot_status();
  TEST_ASSERT_TRUE(s->degraded);
  TEST_ASSERT_TRUE(s->recoveryFailed);
  TEST_ASSERT_EQUAL(4, gCallCount);
  for (int i = 0; i < 4; i++) TEST_ASSERT_EQUAL(i, gCalls[i]);
  TEST_ASSERT_EQUAL(1, s->faultCount);
  TEST_ASSERT_EQUAL_STRING("event init", s->faults[0].step);
}

void test_field_failure_does_not_set_recovery_failed(void) {
  gResult[1] = SYS_ERR_TIMEOUT;
  const boot_step_t steps[] = {
      {"wifi start", BOOT_GROUP_RECOVERY, fake0, {NULL, NULL}},
      {"modbus init", BOOT_GROUP_FIELD, fake1, {NULL, NULL}},
  };
  TEST_ASSERT_FALSE(system_boot_run(steps, 2, NULL));
  TEST_ASSERT_FALSE(system_get_boot_status()->recoveryFailed);
}

void test_null_step_function_is_failure_with_invalid_param(void) {
  const boot_step_t steps[] = {
      {"broken", BOOT_GROUP_FIELD, NULL, {NULL, NULL}},
      {"next", BOOT_GROUP_FIELD, fake0, {NULL, NULL}},
  };
  TEST_ASSERT_FALSE(system_boot_run(steps, 2, NULL));
  const system_boot_status_t* s = system_get_boot_status();
  TEST_ASSERT_EQUAL(1, s->faultCount);
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, s->faults[0].status);
  TEST_ASSERT_FALSE(s->faults[0].skipped);
  TEST_ASSERT_EQUAL(1, gCallCount);
}

// ------------------------------------------------------------ dependencies

void test_failed_dependency_skips_dependent_and_records_skipped(void) {
  gResult[0] = SYS_ERR_NO_MEMORY;  // acquisition init
  const boot_step_t steps[] = {
      {"acquisition init", BOOT_GROUP_FIELD, fake0, {NULL, NULL}},
      {"publisher init", BOOT_GROUP_FIELD, fake1, {NULL, NULL}},
      {"acquisition start", BOOT_GROUP_FIELD, fake2, {"acquisition init", NULL}},
      {"mqtt init", BOOT_GROUP_FIELD, fake3, {NULL, NULL}},
  };
  TEST_ASSERT_FALSE(system_boot_run(steps, 4, hook));

  TEST_ASSERT_EQUAL(0, count_calls(2));  // dependent never called
  TEST_ASSERT_EQUAL(1, count_calls(3));  // later steps still run
  const system_boot_status_t* s = system_get_boot_status();
  TEST_ASSERT_TRUE(s->degraded);
  TEST_ASSERT_EQUAL(2, s->faultCount);
  TEST_ASSERT_EQUAL_STRING("acquisition init", s->faults[0].step);
  TEST_ASSERT_FALSE(s->faults[0].skipped);
  TEST_ASSERT_EQUAL_STRING("acquisition start", s->faults[1].step);
  TEST_ASSERT_TRUE(s->faults[1].skipped);
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_STATE, s->faults[1].status);
  TEST_ASSERT_EQUAL(4, gHookCount);
  TEST_ASSERT_TRUE(gHookSkipped[2]);
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_STATE, gHookStatus[2]);
}

void test_dependency_ok_dependent_runs(void) {
  const boot_step_t steps[] = {
      {"dispatcher init", BOOT_GROUP_FIELD, fake0, {NULL, NULL}},
      {"dispatcher start", BOOT_GROUP_FIELD, fake1, {"dispatcher init", NULL}},
  };
  TEST_ASSERT_FALSE(system_boot_run(steps, 2, NULL));
  TEST_ASSERT_EQUAL(1, count_calls(1));
  TEST_ASSERT_FALSE(system_get_boot_status()->degraded);
}

void test_second_dependency_failed_skips_dependent(void) {
  gResult[2] = SYS_ERR_FAIL;  // dispatcher start
  const boot_step_t steps[] = {
      {"acquisition init", BOOT_GROUP_FIELD, fake0, {NULL, NULL}},
      {"dispatcher init", BOOT_GROUP_FIELD, fake1, {NULL, NULL}},
      {"dispatcher start", BOOT_GROUP_FIELD, fake2, {"dispatcher init", NULL}},
      {"acquisition start", BOOT_GROUP_FIELD, fake3, {"acquisition init", "dispatcher start"}},
  };
  system_boot_run(steps, 4, NULL);
  TEST_ASSERT_EQUAL(0, count_calls(3));
  const system_boot_status_t* s = system_get_boot_status();
  TEST_ASSERT_EQUAL(2, s->faultCount);
  TEST_ASSERT_TRUE(s->faults[1].skipped);
  TEST_ASSERT_EQUAL_STRING("acquisition start", s->faults[1].step);
}

void test_skipped_dependency_propagates_skip(void) {
  gResult[0] = SYS_ERR_FAIL;
  const boot_step_t steps[] = {
      {"a", BOOT_GROUP_FIELD, fake0, {NULL, NULL}},
      {"b", BOOT_GROUP_FIELD, fake1, {"a", NULL}},
      {"c", BOOT_GROUP_FIELD, fake2, {"b", NULL}},
  };
  system_boot_run(steps, 3, NULL);
  TEST_ASSERT_EQUAL(1, gCallCount);
  const system_boot_status_t* s = system_get_boot_status();
  TEST_ASSERT_EQUAL(3, s->faultCount);
  TEST_ASSERT_TRUE(s->faults[1].skipped);
  TEST_ASSERT_TRUE(s->faults[2].skipped);
}

void test_unknown_or_later_dependency_skips_dependent(void) {
  const boot_step_t steps[] = {
      {"a", BOOT_GROUP_FIELD, fake0, {"does not exist", NULL}},
      {"b", BOOT_GROUP_FIELD, fake1, {"c", NULL}},  // c comes later
      {"c", BOOT_GROUP_FIELD, fake2, {NULL, NULL}},
  };
  system_boot_run(steps, 3, NULL);
  TEST_ASSERT_EQUAL(0, count_calls(0));
  TEST_ASSERT_EQUAL(0, count_calls(1));
  TEST_ASSERT_EQUAL(1, count_calls(2));
  TEST_ASSERT_EQUAL(2, system_get_boot_status()->faultCount);
}

void test_skipped_recovery_step_sets_recovery_failed(void) {
  gResult[0] = SYS_ERR_FAIL;
  const boot_step_t steps[] = {
      {"web server init", BOOT_GROUP_RECOVERY, fake0, {NULL, NULL}},
      {"web server start", BOOT_GROUP_RECOVERY, fake1, {"web server init", NULL}},
  };
  TEST_ASSERT_TRUE(system_boot_run(steps, 2, NULL));
  const system_boot_status_t* s = system_get_boot_status();
  TEST_ASSERT_TRUE(s->recoveryFailed);
  TEST_ASSERT_EQUAL(0, count_calls(1));
  TEST_ASSERT_TRUE(s->faults[1].skipped);
}

void test_duplicate_name_first_step_decides_when_it_failed(void) {
  gResult[0] = SYS_ERR_FAIL;  // first "a" fails, second "a" succeeds
  const boot_step_t steps[] = {
      {"a", BOOT_GROUP_FIELD, fake0, {NULL, NULL}},
      {"a", BOOT_GROUP_FIELD, fake1, {NULL, NULL}},
      {"b", BOOT_GROUP_FIELD, fake2, {"a", NULL}},
  };
  system_boot_run(steps, 3, NULL);
  TEST_ASSERT_EQUAL(1, count_calls(1));  // both "a" steps run
  TEST_ASSERT_EQUAL(0, count_calls(2));  // first "a" decides: b skipped
  TEST_ASSERT_TRUE(system_get_boot_status()->faults[1].skipped);
}

void test_duplicate_name_first_step_decides_when_it_succeeded(void) {
  gResult[1] = SYS_ERR_FAIL;  // first "a" succeeds, second "a" fails
  const boot_step_t steps[] = {
      {"a", BOOT_GROUP_FIELD, fake0, {NULL, NULL}},
      {"a", BOOT_GROUP_FIELD, fake1, {NULL, NULL}},
      {"b", BOOT_GROUP_FIELD, fake2, {"a", NULL}},
  };
  system_boot_run(steps, 3, NULL);
  TEST_ASSERT_EQUAL(1, count_calls(2));  // first "a" decides: b runs
  TEST_ASSERT_EQUAL(1, system_get_boot_status()->faultCount);
}

void test_dependency_beyond_max_steps_is_unresolved(void) {
  const int n = BOOT_MAX_STEPS + 2;
  static boot_step_t steps[BOOT_MAX_STEPS + 2];
  static char names[BOOT_MAX_STEPS + 2][8];
  for (int i = 0; i < n; i++) {
    snprintf(names[i], sizeof(names[i]), "s%d", i);
    steps[i].name = names[i];
    steps[i].group = BOOT_GROUP_FIELD;
    steps[i].fn = (i == BOOT_MAX_STEPS + 1) ? fake1 : fake0;
    steps[i].dependsOn[0] = NULL;
    steps[i].dependsOn[1] = NULL;
  }
  steps[BOOT_MAX_STEPS].dependsOn[0] = "s0";                       // late step, early dependency
  steps[BOOT_MAX_STEPS + 1].dependsOn[0] = names[BOOT_MAX_STEPS];  // dependency at index 32

  system_boot_run(steps, (size_t)n, NULL);
  TEST_ASSERT_EQUAL(n - 1, count_calls(0));  // every step but the last ran, incl. index 32
  TEST_ASSERT_EQUAL(0, count_calls(1));      // dependency at index >= BOOT_MAX_STEPS: skipped
  const system_boot_status_t* s = system_get_boot_status();
  TEST_ASSERT_EQUAL(1, s->faultCount);
  TEST_ASSERT_TRUE(s->faults[0].skipped);
  TEST_ASSERT_EQUAL_STRING(names[BOOT_MAX_STEPS + 1], s->faults[0].step);
}

// ------------------------------------------------------------ completion

void test_not_complete_after_reset_and_run(void) {
  TEST_ASSERT_FALSE(system_boot_is_complete());
  const boot_step_t steps[] = {{"a", BOOT_GROUP_FIELD, fake0, {NULL, NULL}}};
  system_boot_run(steps, 1, NULL);
  TEST_ASSERT_FALSE(system_boot_is_complete());  // the runner never marks complete
}

void test_mark_complete_then_reset_clears_it(void) {
  system_boot_mark_complete();
  TEST_ASSERT_TRUE(system_boot_is_complete());
  system_boot_reset();
  TEST_ASSERT_FALSE(system_boot_is_complete());
}

void test_fault_count_acquire_load_matches_stored_entries(void) {
  gResult[0] = SYS_ERR_FAIL;
  const boot_step_t steps[] = {
      {"a", BOOT_GROUP_FIELD, fake0, {NULL, NULL}},
      {"b", BOOT_GROUP_FIELD, fake0, {NULL, NULL}},
  };
  system_boot_run(steps, 2, NULL);
  const system_boot_status_t* s = system_get_boot_status();
  uint8_t n = __atomic_load_n(&s->faultCount, __ATOMIC_ACQUIRE);
  TEST_ASSERT_EQUAL(2, n);
  TEST_ASSERT_EQUAL_STRING("b", s->faults[n - 1].step);
}

// ------------------------------------------------------------ limits

void test_more_failures_than_capacity_caps_count_and_totals_all(void) {
  const int n = SYSTEM_MAX_BOOT_FAULTS + 3;
  boot_step_t steps[SYSTEM_MAX_BOOT_FAULTS + 3];
  static char names[SYSTEM_MAX_BOOT_FAULTS + 3][8];
  gResult[0] = SYS_ERR_FAIL;
  for (int i = 0; i < n; i++) {
    names[i][0] = 's';
    names[i][1] = (char)('A' + i);
    names[i][2] = '\0';
    steps[i].name = names[i];
    steps[i].group = BOOT_GROUP_FIELD;
    steps[i].fn = fake0;
    steps[i].dependsOn[0] = NULL;
    steps[i].dependsOn[1] = NULL;
  }
  system_boot_run(steps, (size_t)n, NULL);

  const system_boot_status_t* s = system_get_boot_status();
  TEST_ASSERT_EQUAL(n, gCallCount);
  TEST_ASSERT_EQUAL(SYSTEM_MAX_BOOT_FAULTS, s->faultCount);
  TEST_ASSERT_EQUAL(n, s->faultTotal);
  TEST_ASSERT_EQUAL_STRING("sA", s->faults[0].step);
  TEST_ASSERT_EQUAL_STRING(names[SYSTEM_MAX_BOOT_FAULTS - 1],
                           s->faults[SYSTEM_MAX_BOOT_FAULTS - 1].step);
}

void test_fault_total_saturates_at_255(void) {
  gResult[0] = SYS_ERR_FAIL;
  const boot_step_t steps[] = {{"x", BOOT_GROUP_FIELD, fake0, {NULL, NULL}}};
  for (int i = 0; i < 300; i++) system_boot_run(steps, 1, NULL);
  const system_boot_status_t* s = system_get_boot_status();
  TEST_ASSERT_EQUAL(255, s->faultTotal);
  TEST_ASSERT_EQUAL(SYSTEM_MAX_BOOT_FAULTS, s->faultCount);
}

void test_long_step_name_is_truncated_and_nul_terminated(void) {
  gResult[0] = SYS_ERR_FAIL;
  const char* longName = "a step name that is much longer than the field";
  const boot_step_t steps[] = {{longName, BOOT_GROUP_FIELD, fake0, {NULL, NULL}}};
  system_boot_run(steps, 1, NULL);

  const system_boot_status_t* s = system_get_boot_status();
  TEST_ASSERT_EQUAL(SYSTEM_BOOT_STEP_NAME_LEN - 1, strlen(s->faults[0].step));
  TEST_ASSERT_EQUAL('\0', s->faults[0].step[SYSTEM_BOOT_STEP_NAME_LEN - 1]);
  TEST_ASSERT_EQUAL_MEMORY(longName, s->faults[0].step, SYSTEM_BOOT_STEP_NAME_LEN - 1);
}

void test_exact_length_name_is_kept_whole(void) {
  gResult[0] = SYS_ERR_FAIL;
  const char* name = "abcdefghijklmnopqrstuvw";  // 23 chars = field - 1
  const boot_step_t steps[] = {{name, BOOT_GROUP_FIELD, fake0, {NULL, NULL}}};
  system_boot_run(steps, 1, NULL);
  TEST_ASSERT_EQUAL_STRING(name, system_get_boot_status()->faults[0].step);
}

void test_null_step_name_is_recorded_as_empty_string(void) {
  gResult[0] = SYS_ERR_FAIL;
  const boot_step_t steps[] = {{NULL, BOOT_GROUP_FIELD, fake0, {NULL, NULL}}};
  system_boot_run(steps, 1, NULL);
  TEST_ASSERT_EQUAL_STRING("", system_get_boot_status()->faults[0].step);
}

// ------------------------------------------------------------ reset / edges

void test_reset_clears_status_between_runs(void) {
  gResult[0] = SYS_ERR_FAIL;
  const boot_step_t steps[] = {{"r", BOOT_GROUP_RECOVERY, fake0, {NULL, NULL}}};
  system_boot_run(steps, 1, NULL);
  TEST_ASSERT_TRUE(system_get_boot_status()->degraded);

  system_boot_reset();
  const system_boot_status_t* s = system_get_boot_status();
  TEST_ASSERT_FALSE(s->degraded);
  TEST_ASSERT_FALSE(s->recoveryFailed);
  TEST_ASSERT_EQUAL(0, s->faultCount);
  TEST_ASSERT_EQUAL(0, s->faultTotal);
  TEST_ASSERT_EQUAL_STRING("", s->faults[0].step);

  gResult[0] = SYS_OK;
  TEST_ASSERT_FALSE(system_boot_run(steps, 1, NULL));
  TEST_ASSERT_FALSE(system_get_boot_status()->degraded);
}

void test_return_value_reflects_only_this_run(void) {
  gResult[0] = SYS_ERR_FAIL;
  const boot_step_t bad[] = {{"r", BOOT_GROUP_RECOVERY, fake0, {NULL, NULL}}};
  const boot_step_t good[] = {{"f", BOOT_GROUP_FIELD, fake1, {NULL, NULL}}};
  TEST_ASSERT_TRUE(system_boot_run(bad, 1, NULL));
  TEST_ASSERT_FALSE(system_boot_run(good, 1, NULL));
  TEST_ASSERT_TRUE(system_get_boot_status()->recoveryFailed);  // status accumulates
}

void test_empty_table_is_ok(void) {
  TEST_ASSERT_FALSE(system_boot_run(NULL, 0, NULL));
  TEST_ASSERT_FALSE(system_get_boot_status()->degraded);
}

void test_null_table_with_count_reports_recovery_failed(void) {
  TEST_ASSERT_TRUE(system_boot_run(NULL, 3, hook));
  const system_boot_status_t* s = system_get_boot_status();
  TEST_ASSERT_TRUE(s->degraded);
  TEST_ASSERT_TRUE(s->recoveryFailed);
  TEST_ASSERT_EQUAL(0, gHookCount);
}

// ------------------------------------------------------------ field gate (ISS-005)

static bool gFieldEnabled = true;
static int gGateCalls = 0;
static bool gate(void) {
  gGateCalls++;
  return gFieldEnabled;
}
// A RECOVERY step that decides safe mode, like the "health record" step.
static sys_status_t decide_safe_mode(void) {
  gFieldEnabled = false;
  return run_fake(0);
}

void test_gate_closed_field_steps_not_run_and_not_faults(void) {
  gFieldEnabled = true;
  gGateCalls = 0;
  const boot_step_t steps[] = {
      {"logger init", BOOT_GROUP_RECOVERY, fake1, {NULL, NULL}},
      {"health record", BOOT_GROUP_RECOVERY, decide_safe_mode, {NULL, NULL}},
      {"web server start", BOOT_GROUP_RECOVERY, fake2, {NULL, NULL}},
      {"modbus init", BOOT_GROUP_FIELD, fake3, {NULL, NULL}},
      {"acq init", BOOT_GROUP_FIELD, fake4, {NULL, NULL}},
      {"wifi start", BOOT_GROUP_RECOVERY, fake5, {NULL, NULL}},
      {"acq start", BOOT_GROUP_FIELD, fake4, {"acq init", NULL}},
  };
  bool recoveryFailed = system_boot_run_gated(steps, 7, hook, gate);

  TEST_ASSERT_FALSE(recoveryFailed);
  TEST_ASSERT_EQUAL(0, count_calls(3));
  TEST_ASSERT_EQUAL(0, count_calls(4));
  TEST_ASSERT_EQUAL(1, count_calls(5));  // RECOVERY after FIELD still runs
  TEST_ASSERT_EQUAL(3, gGateCalls);      // asked at every FIELD step, never for RECOVERY
  const system_boot_status_t* s = system_get_boot_status();
  TEST_ASSERT_TRUE(s->safeMode);
  TEST_ASSERT_EQUAL(3, s->notRunTotal);
  TEST_ASSERT_FALSE(s->degraded);
  TEST_ASSERT_FALSE(s->recoveryFailed);
  TEST_ASSERT_EQUAL(0, s->faultCount);
  TEST_ASSERT_EQUAL(0, s->faultTotal);
  TEST_ASSERT_EQUAL(4, gHookCount);  // only the steps that ran
  TEST_ASSERT_EQUAL_STRING("wifi start", gHookName[3]);
}

void test_gate_open_runs_everything(void) {
  gFieldEnabled = true;
  const boot_step_t steps[] = {
      {"r", BOOT_GROUP_RECOVERY, fake0, {NULL, NULL}},
      {"f", BOOT_GROUP_FIELD, fake1, {NULL, NULL}},
      {"g", BOOT_GROUP_FIELD, fake2, {"f", NULL}},
  };
  TEST_ASSERT_FALSE(system_boot_run_gated(steps, 3, hook, gate));
  TEST_ASSERT_EQUAL(3, gCallCount);
  const system_boot_status_t* s = system_get_boot_status();
  TEST_ASSERT_FALSE(s->safeMode);
  TEST_ASSERT_EQUAL(0, s->notRunTotal);
}

void test_gate_null_same_as_plain_run(void) {
  gResult[1] = SYS_ERR_FAIL;
  const boot_step_t steps[] = {
      {"r", BOOT_GROUP_RECOVERY, fake0, {NULL, NULL}},
      {"f", BOOT_GROUP_FIELD, fake1, {NULL, NULL}},
  };
  TEST_ASSERT_FALSE(system_boot_run_gated(steps, 2, hook, NULL));
  const system_boot_status_t* s = system_get_boot_status();
  TEST_ASSERT_FALSE(s->safeMode);
  TEST_ASSERT_EQUAL(1, s->faultCount);
  TEST_ASSERT_EQUAL(2, gHookCount);
}

void test_gate_never_applies_to_recovery_steps(void) {
  gFieldEnabled = false;
  gGateCalls = 0;
  const boot_step_t steps[] = {
      {"a", BOOT_GROUP_RECOVERY, fake0, {NULL, NULL}},
      {"b", BOOT_GROUP_RECOVERY, fake1, {"a", NULL}},
  };
  TEST_ASSERT_FALSE(system_boot_run_gated(steps, 2, hook, gate));
  TEST_ASSERT_EQUAL(2, gCallCount);
  TEST_ASSERT_EQUAL(0, gGateCalls);
  TEST_ASSERT_FALSE(system_get_boot_status()->safeMode);
}

void test_gate_closed_field_failure_before_gate_still_recorded(void) {
  // A FIELD step that ran (and failed) before the gate closed stays a fault.
  gFieldEnabled = true;
  gResult[1] = SYS_ERR_FAIL;
  const boot_step_t steps[] = {
      {"f1", BOOT_GROUP_FIELD, fake1, {NULL, NULL}},
      {"decide", BOOT_GROUP_RECOVERY, decide_safe_mode, {NULL, NULL}},
      {"f2", BOOT_GROUP_FIELD, fake2, {NULL, NULL}},
  };
  system_boot_run_gated(steps, 3, NULL, gate);
  const system_boot_status_t* s = system_get_boot_status();
  TEST_ASSERT_EQUAL(1, s->faultCount);
  TEST_ASSERT_EQUAL_STRING("f1", s->faults[0].step);
  TEST_ASSERT_TRUE(s->safeMode);
  TEST_ASSERT_EQUAL(1, s->notRunTotal);
  TEST_ASSERT_EQUAL(0, count_calls(2));
}

void test_recovery_depending_on_gated_field_step_is_skipped_fault(void) {
  // Not allowed by the real table (test_system_boot_table); the runner still
  // never runs a step on an unmet dependency.
  gFieldEnabled = false;
  const boot_step_t steps[] = {
      {"f", BOOT_GROUP_FIELD, fake0, {NULL, NULL}},
      {"r", BOOT_GROUP_RECOVERY, fake1, {"f", NULL}},
  };
  TEST_ASSERT_TRUE(system_boot_run_gated(steps, 2, NULL, gate));
  const system_boot_status_t* s = system_get_boot_status();
  TEST_ASSERT_EQUAL(0, gCallCount);
  TEST_ASSERT_EQUAL(1, s->faultCount);
  TEST_ASSERT_TRUE(s->faults[0].skipped);
  TEST_ASSERT_TRUE(s->recoveryFailed);
}

void test_reset_clears_safe_mode(void) {
  gFieldEnabled = false;
  const boot_step_t steps[] = {{"f", BOOT_GROUP_FIELD, fake0, {NULL, NULL}}};
  system_boot_run_gated(steps, 1, NULL, gate);
  TEST_ASSERT_TRUE(system_get_boot_status()->safeMode);
  system_boot_reset();
  TEST_ASSERT_FALSE(system_get_boot_status()->safeMode);
  TEST_ASSERT_EQUAL(0, system_get_boot_status()->notRunTotal);
}

void test_not_run_total_saturates(void) {
  gFieldEnabled = false;
  const boot_step_t steps[] = {{"f", BOOT_GROUP_FIELD, fake0, {NULL, NULL}}};
  for (int i = 0; i < 300; i++) system_boot_run_gated(steps, 1, NULL, gate);
  TEST_ASSERT_EQUAL(255, system_get_boot_status()->notRunTotal);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_gate_closed_field_steps_not_run_and_not_faults);
  RUN_TEST(test_gate_open_runs_everything);
  RUN_TEST(test_gate_null_same_as_plain_run);
  RUN_TEST(test_gate_never_applies_to_recovery_steps);
  RUN_TEST(test_gate_closed_field_failure_before_gate_still_recorded);
  RUN_TEST(test_recovery_depending_on_gated_field_step_is_skipped_fault);
  RUN_TEST(test_reset_clears_safe_mode);
  RUN_TEST(test_not_run_total_saturates);
  RUN_TEST(test_all_ok_not_degraded_and_every_step_runs_once_in_order);
  RUN_TEST(test_status_pointer_is_stable_and_never_null);
  RUN_TEST(test_field_failure_later_steps_still_run_and_fault_recorded);
  RUN_TEST(test_field_out_of_memory_is_recorded_like_any_failure);
  RUN_TEST(test_recovery_failure_sets_recovery_failed_and_later_steps_run);
  RUN_TEST(test_field_failure_does_not_set_recovery_failed);
  RUN_TEST(test_null_step_function_is_failure_with_invalid_param);
  RUN_TEST(test_failed_dependency_skips_dependent_and_records_skipped);
  RUN_TEST(test_dependency_ok_dependent_runs);
  RUN_TEST(test_second_dependency_failed_skips_dependent);
  RUN_TEST(test_skipped_dependency_propagates_skip);
  RUN_TEST(test_unknown_or_later_dependency_skips_dependent);
  RUN_TEST(test_skipped_recovery_step_sets_recovery_failed);
  RUN_TEST(test_duplicate_name_first_step_decides_when_it_failed);
  RUN_TEST(test_duplicate_name_first_step_decides_when_it_succeeded);
  RUN_TEST(test_dependency_beyond_max_steps_is_unresolved);
  RUN_TEST(test_not_complete_after_reset_and_run);
  RUN_TEST(test_mark_complete_then_reset_clears_it);
  RUN_TEST(test_fault_count_acquire_load_matches_stored_entries);
  RUN_TEST(test_more_failures_than_capacity_caps_count_and_totals_all);
  RUN_TEST(test_fault_total_saturates_at_255);
  RUN_TEST(test_long_step_name_is_truncated_and_nul_terminated);
  RUN_TEST(test_exact_length_name_is_kept_whole);
  RUN_TEST(test_null_step_name_is_recorded_as_empty_string);
  RUN_TEST(test_reset_clears_status_between_runs);
  RUN_TEST(test_return_value_reflects_only_this_run);
  RUN_TEST(test_empty_table_is_ok);
  RUN_TEST(test_null_table_with_count_reports_recovery_failed);
  return UNITY_END();
}
