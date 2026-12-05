// Host-side unit tests for the task lifecycle decisions (system_task_fsm, ISS-006).
// Run with:  pio test -e native -f test_system_task

#include <unity.h>

#include "system_task_fsm.h"
#include "system_watch.h"

static system_task_fsm_t f;

void setUp(void) { system_task_fsm_reset(&f); }
void tearDown(void) {}

// Drive a full stop: begin + (task exited or not) + end.
static sys_status_t stop_with(bool taskExits) {
  bool mustWait = false;
  sys_status_t st = system_task_fsm_stop_begin(&f, &mustWait);
  if (st != SYS_OK) return st;
  if (mustWait && taskExits) system_task_fsm_on_exit(&f);
  return system_task_fsm_stop_end(&f);
}

// ------------------------------------------------------------ reset / start

void test_reset_is_idle_not_running_not_alive(void) {
  TEST_ASSERT_EQUAL(SYSTEM_TASK_PHASE_IDLE, f.phase);
  TEST_ASSERT_FALSE(f.run);
  TEST_ASSERT_FALSE(f.alive);
}

void test_start_from_idle_runs(void) {
  TEST_ASSERT_EQUAL(SYS_OK, system_task_fsm_start(&f));
  TEST_ASSERT_EQUAL(SYSTEM_TASK_PHASE_RUNNING, f.phase);
  TEST_ASSERT_TRUE(f.run);
  TEST_ASSERT_TRUE(f.alive);
}

void test_start_refused_while_running(void) {
  system_task_fsm_start(&f);
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_STATE, system_task_fsm_start(&f));
  TEST_ASSERT_EQUAL(SYSTEM_TASK_PHASE_RUNNING, f.phase);
  TEST_ASSERT_TRUE(f.alive);
}

void test_start_refused_while_stopping(void) {
  system_task_fsm_start(&f);
  TEST_ASSERT_EQUAL(SYS_ERR_TIMEOUT, stop_with(false));
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_STATE, system_task_fsm_start(&f));
  TEST_ASSERT_EQUAL(SYSTEM_TASK_PHASE_STOPPING, f.phase);
}

void test_start_refused_after_self_exit_until_stopped(void) {
  // Task ended on its own while RUNNING: controller must stop() it first.
  system_task_fsm_start(&f);
  TEST_ASSERT_TRUE(system_task_fsm_on_exit(&f));
  TEST_ASSERT_EQUAL(SYSTEM_TASK_PHASE_RUNNING, f.phase);
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_STATE, system_task_fsm_start(&f));
  TEST_ASSERT_EQUAL(SYS_OK, stop_with(false));  // exit was already reported
  TEST_ASSERT_EQUAL(SYSTEM_TASK_PHASE_IDLE, f.phase);
  TEST_ASSERT_EQUAL(SYS_OK, system_task_fsm_start(&f));
}

void test_start_refused_when_idle_but_alive(void) {
  // Defensive: an inconsistent IDLE with a live task must never allow a second task.
  f.alive = true;
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_STATE, system_task_fsm_start(&f));
  TEST_ASSERT_EQUAL(SYSTEM_TASK_PHASE_IDLE, f.phase);
}

void test_start_failed_returns_to_idle(void) {
  system_task_fsm_start(&f);
  system_task_fsm_start_failed(&f);
  TEST_ASSERT_EQUAL(SYSTEM_TASK_PHASE_IDLE, f.phase);
  TEST_ASSERT_FALSE(f.run);
  TEST_ASSERT_FALSE(f.alive);
  TEST_ASSERT_EQUAL(SYS_OK, system_task_fsm_start(&f));
}

void test_start_failed_ignored_unless_running(void) {
  system_task_fsm_start(&f);
  stop_with(false);  // STOPPING, alive
  system_task_fsm_start_failed(&f);
  TEST_ASSERT_EQUAL(SYSTEM_TASK_PHASE_STOPPING, f.phase);
  TEST_ASSERT_TRUE(f.alive);
}

// ------------------------------------------------------------ stop

void test_stop_begin_from_running_clears_run_and_waits(void) {
  system_task_fsm_start(&f);
  bool mustWait = false;
  TEST_ASSERT_EQUAL(SYS_OK, system_task_fsm_stop_begin(&f, &mustWait));
  TEST_ASSERT_TRUE(mustWait);
  TEST_ASSERT_FALSE(f.run);
  TEST_ASSERT_EQUAL(SYSTEM_TASK_PHASE_STOPPING, f.phase);
}

void test_stop_with_exit_returns_idle_ok(void) {
  system_task_fsm_start(&f);
  TEST_ASSERT_EQUAL(SYS_OK, stop_with(true));
  TEST_ASSERT_EQUAL(SYSTEM_TASK_PHASE_IDLE, f.phase);
  TEST_ASSERT_FALSE(f.alive);
  TEST_ASSERT_FALSE(f.run);
}

void test_stop_timeout_keeps_stopping(void) {
  system_task_fsm_start(&f);
  TEST_ASSERT_EQUAL(SYS_ERR_TIMEOUT, stop_with(false));
  TEST_ASSERT_EQUAL(SYSTEM_TASK_PHASE_STOPPING, f.phase);
  TEST_ASSERT_TRUE(f.alive);
  TEST_ASSERT_FALSE(f.run);
}

void test_stop_retry_after_timeout_waits_again(void) {
  system_task_fsm_start(&f);
  stop_with(false);
  bool mustWait = false;
  TEST_ASSERT_EQUAL(SYS_OK, system_task_fsm_stop_begin(&f, &mustWait));
  TEST_ASSERT_TRUE(mustWait);
  TEST_ASSERT_EQUAL(SYSTEM_TASK_PHASE_STOPPING, f.phase);
}

void test_stop_retry_times_out_again_while_alive(void) {
  system_task_fsm_start(&f);
  TEST_ASSERT_EQUAL(SYS_ERR_TIMEOUT, stop_with(false));
  TEST_ASSERT_EQUAL(SYS_ERR_TIMEOUT, stop_with(false));
  TEST_ASSERT_EQUAL(SYSTEM_TASK_PHASE_STOPPING, f.phase);
}

void test_late_exit_then_stop_retry_returns_idle(void) {
  system_task_fsm_start(&f);
  TEST_ASSERT_EQUAL(SYS_ERR_TIMEOUT, stop_with(false));
  TEST_ASSERT_TRUE(system_task_fsm_on_exit(&f));     // task finally exits
  TEST_ASSERT_EQUAL(SYSTEM_TASK_PHASE_STOPPING, f.phase);  // still refuses start
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_STATE, system_task_fsm_start(&f));
  TEST_ASSERT_EQUAL(SYS_OK, stop_with(false));
  TEST_ASSERT_EQUAL(SYSTEM_TASK_PHASE_IDLE, f.phase);
  TEST_ASSERT_EQUAL(SYS_OK, system_task_fsm_start(&f));
}

void test_stop_when_idle_is_ok_and_does_not_wait(void) {
  bool mustWait = true;
  TEST_ASSERT_EQUAL(SYS_OK, system_task_fsm_stop_begin(&f, &mustWait));
  TEST_ASSERT_FALSE(mustWait);
  TEST_ASSERT_EQUAL(SYS_OK, system_task_fsm_stop_end(&f));
  TEST_ASSERT_EQUAL(SYSTEM_TASK_PHASE_IDLE, f.phase);
}

void test_stop_end_without_begin_is_invalid_state(void) {
  system_task_fsm_start(&f);
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_STATE, system_task_fsm_stop_end(&f));
  TEST_ASSERT_EQUAL(SYSTEM_TASK_PHASE_RUNNING, f.phase);
  TEST_ASSERT_TRUE(f.run);
}

void test_full_cycles_start_stop_start(void) {
  for (int i = 0; i < 3; i++) {
    TEST_ASSERT_EQUAL(SYS_OK, system_task_fsm_start(&f));
    TEST_ASSERT_EQUAL(SYS_OK, stop_with(true));
  }
  TEST_ASSERT_EQUAL(SYSTEM_TASK_PHASE_IDLE, f.phase);
}

// ------------------------------------------------------------ exit signals

void test_exit_reported_once(void) {
  system_task_fsm_start(&f);
  TEST_ASSERT_TRUE(system_task_fsm_on_exit(&f));
  TEST_ASSERT_FALSE(system_task_fsm_on_exit(&f));
  TEST_ASSERT_FALSE(f.alive);
  TEST_ASSERT_FALSE(f.run);
}

void test_stale_exit_when_idle_is_ignored(void) {
  TEST_ASSERT_FALSE(system_task_fsm_on_exit(&f));
  TEST_ASSERT_EQUAL(SYSTEM_TASK_PHASE_IDLE, f.phase);
  TEST_ASSERT_EQUAL(SYS_OK, system_task_fsm_start(&f));
}

void test_stale_exit_cannot_complete_new_stop(void) {
  // Old task's exit report arrives after the new task was started:
  // in the adapter only the live task reports (alive=true), so a stale
  // report is one made when nothing is alive. Model: old cycle completes,
  // a duplicate report is ignored, the new task's stop still times out.
  system_task_fsm_start(&f);
  TEST_ASSERT_EQUAL(SYS_OK, stop_with(true));
  TEST_ASSERT_FALSE(system_task_fsm_on_exit(&f));  // duplicate, stale
  TEST_ASSERT_EQUAL(SYS_OK, system_task_fsm_start(&f));
  TEST_ASSERT_EQUAL(SYS_ERR_TIMEOUT, stop_with(false));
  TEST_ASSERT_TRUE(f.alive);
}

void test_stop_end_decides_on_alive_not_on_signal(void) {
  // A stray wake-up of the waiting stop() (semaphore given without an exit)
  // must not complete the stop while the task is alive.
  system_task_fsm_start(&f);
  bool mustWait = false;
  system_task_fsm_stop_begin(&f, &mustWait);
  TEST_ASSERT_EQUAL(SYS_ERR_TIMEOUT, system_task_fsm_stop_end(&f));
  TEST_ASSERT_EQUAL(SYSTEM_TASK_PHASE_STOPPING, f.phase);
}

// ------------------------------------------------------------ NULL / params

void test_null_fsm_rejected(void) {
  bool mustWait = true;
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, system_task_fsm_start(NULL));
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, system_task_fsm_stop_begin(NULL, &mustWait));
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, system_task_fsm_stop_end(NULL));
  TEST_ASSERT_FALSE(system_task_fsm_on_exit(NULL));
  system_task_fsm_reset(NULL);         // must not crash
  system_task_fsm_start_failed(NULL);  // must not crash
}

void test_stop_begin_null_mustwait_rejected_without_change(void) {
  system_task_fsm_start(&f);
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, system_task_fsm_stop_begin(&f, NULL));
  TEST_ASSERT_EQUAL(SYSTEM_TASK_PHASE_RUNNING, f.phase);
  TEST_ASSERT_TRUE(f.run);
}

void test_params_valid(void) {
  TEST_ASSERT_EQUAL(SYS_OK, system_task_check_params("publisher", 4096, 5, 1));
  TEST_ASSERT_EQUAL(SYS_OK, system_task_check_params("x", SYSTEM_TASK_MIN_STACK_BYTES, 1, 0));
  TEST_ASSERT_EQUAL(SYS_OK, system_task_check_params("x", SYSTEM_TASK_MAX_STACK_BYTES, SYSTEM_TASK_MAX_PRIORITY, 1));
}

void test_params_bad_name(void) {
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, system_task_check_params(NULL, 4096, 5, 1));
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, system_task_check_params("", 4096, 5, 1));
}

void test_params_bad_stack(void) {
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, system_task_check_params("x", 0, 5, 1));
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, system_task_check_params("x", SYSTEM_TASK_MIN_STACK_BYTES - 1, 5, 1));
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, system_task_check_params("x", SYSTEM_TASK_MAX_STACK_BYTES + 1, 5, 1));
}

void test_params_bad_priority(void) {
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, system_task_check_params("x", 4096, 0, 1));
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, system_task_check_params("x", 4096, SYSTEM_TASK_MAX_PRIORITY + 1, 1));
}

void test_params_bad_core(void) {
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, system_task_check_params("x", 4096, 5, -1));
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, system_task_check_params("x", 4096, 5, 2));
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, system_task_check_params("x", 4096, 5, 0x7FFFFFFF));
}

void test_phase_names(void) {
  TEST_ASSERT_EQUAL_STRING("idle", system_task_phase_name(SYSTEM_TASK_PHASE_IDLE));
  TEST_ASSERT_EQUAL_STRING("running", system_task_phase_name(SYSTEM_TASK_PHASE_RUNNING));
  TEST_ASSERT_EQUAL_STRING("stopping", system_task_phase_name(SYSTEM_TASK_PHASE_STOPPING));
  TEST_ASSERT_EQUAL_STRING("unknown", system_task_phase_name((system_task_phase_t)0));
}

// ------------------------------------------------------------ sliced waits (ISS-005)

void test_wait_slice_caps_long_waits(void) {
  TEST_ASSERT_EQUAL_UINT32(1000u, system_task_wait_slice(20000u, false, 1000u));
  TEST_ASSERT_EQUAL_UINT32(1000u, system_task_wait_slice(1001u, false, 1000u));
}

void test_wait_slice_short_and_exact_waits_in_one_slice(void) {
  TEST_ASSERT_EQUAL_UINT32(1000u, system_task_wait_slice(1000u, false, 1000u));
  TEST_ASSERT_EQUAL_UINT32(999u, system_task_wait_slice(999u, false, 1000u));
  TEST_ASSERT_EQUAL_UINT32(1u, system_task_wait_slice(1u, false, 1000u));
}

void test_wait_slice_zero_remaining_ends_the_wait(void) {
  TEST_ASSERT_EQUAL_UINT32(0u, system_task_wait_slice(0u, false, 1000u));
}

void test_wait_slice_forever_never_ends(void) {
  TEST_ASSERT_EQUAL_UINT32(1000u, system_task_wait_slice(0u, true, 1000u));
  TEST_ASSERT_EQUAL_UINT32(1000u, system_task_wait_slice(5u, true, 1000u));
  TEST_ASSERT_EQUAL_UINT32(1000u, system_task_wait_slice(0xFFFFFFFFu, true, 1000u));
}

void test_watch_budget_zero_means_unwatched_and_is_ok(void) {
  TEST_ASSERT_EQUAL(SYS_OK, system_task_check_watch_budget(0u));
}

void test_watch_budget_below_minimum_rejected(void) {
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, system_task_check_watch_budget(1u));
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, system_task_check_watch_budget(1000u));
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, system_task_check_watch_budget(SYSTEM_WATCH_MIN_BUDGET_MS - 1u));
  TEST_ASSERT_EQUAL(SYS_OK, system_task_check_watch_budget(SYSTEM_WATCH_MIN_BUDGET_MS));
}

void test_watch_budget_above_maximum_rejected(void) {
  TEST_ASSERT_EQUAL(SYS_OK, system_task_check_watch_budget(SYSTEM_WATCH_MAX_BUDGET_MS));
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, system_task_check_watch_budget(SYSTEM_WATCH_MAX_BUDGET_MS + 1u));
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, system_task_check_watch_budget(0xFFFFFFFFu));
}

void test_watch_budget_minimum_covers_slice_and_monitor_period(void) {
  // A beat can be one wait slice old when the monitor (1 s period) looks, plus jitter.
  TEST_ASSERT_TRUE(SYSTEM_WATCH_MIN_BUDGET_MS >= 2u * SYSTEM_TASK_WAIT_SLICE_MS + 1000u);
}

void test_wait_slice_constant_is_one_second(void) {
  // system_monitor checks every second; a watched task beats at least this often while waiting.
  TEST_ASSERT_EQUAL_UINT32(1000u, SYSTEM_TASK_WAIT_SLICE_MS);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_reset_is_idle_not_running_not_alive);
  RUN_TEST(test_start_from_idle_runs);
  RUN_TEST(test_start_refused_while_running);
  RUN_TEST(test_start_refused_while_stopping);
  RUN_TEST(test_start_refused_after_self_exit_until_stopped);
  RUN_TEST(test_start_refused_when_idle_but_alive);
  RUN_TEST(test_start_failed_returns_to_idle);
  RUN_TEST(test_start_failed_ignored_unless_running);
  RUN_TEST(test_stop_begin_from_running_clears_run_and_waits);
  RUN_TEST(test_stop_with_exit_returns_idle_ok);
  RUN_TEST(test_stop_timeout_keeps_stopping);
  RUN_TEST(test_stop_retry_after_timeout_waits_again);
  RUN_TEST(test_stop_retry_times_out_again_while_alive);
  RUN_TEST(test_late_exit_then_stop_retry_returns_idle);
  RUN_TEST(test_stop_when_idle_is_ok_and_does_not_wait);
  RUN_TEST(test_stop_end_without_begin_is_invalid_state);
  RUN_TEST(test_full_cycles_start_stop_start);
  RUN_TEST(test_exit_reported_once);
  RUN_TEST(test_stale_exit_when_idle_is_ignored);
  RUN_TEST(test_stale_exit_cannot_complete_new_stop);
  RUN_TEST(test_stop_end_decides_on_alive_not_on_signal);
  RUN_TEST(test_null_fsm_rejected);
  RUN_TEST(test_stop_begin_null_mustwait_rejected_without_change);
  RUN_TEST(test_params_valid);
  RUN_TEST(test_params_bad_name);
  RUN_TEST(test_params_bad_stack);
  RUN_TEST(test_params_bad_priority);
  RUN_TEST(test_params_bad_core);
  RUN_TEST(test_phase_names);
  RUN_TEST(test_wait_slice_caps_long_waits);
  RUN_TEST(test_wait_slice_short_and_exact_waits_in_one_slice);
  RUN_TEST(test_wait_slice_zero_remaining_ends_the_wait);
  RUN_TEST(test_wait_slice_forever_never_ends);
  RUN_TEST(test_wait_slice_constant_is_one_second);
  RUN_TEST(test_watch_budget_zero_means_unwatched_and_is_ok);
  RUN_TEST(test_watch_budget_below_minimum_rejected);
  RUN_TEST(test_watch_budget_above_maximum_rejected);
  RUN_TEST(test_watch_budget_minimum_covers_slice_and_monitor_period);
  return UNITY_END();
}
