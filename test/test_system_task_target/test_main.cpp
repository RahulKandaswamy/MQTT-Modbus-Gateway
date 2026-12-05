// On-target tests for the FreeRTOS task-lifecycle helper (system_task, ISS-006).
// Runs on the ESP32-S3 only (ignored by [env:native] via test_ignore = test_*_target).
//
// Build only:   pio test -e esp32-s3-relay-1ch -f test_system_task_target --without-uploading --without-testing
// Flash + run:  pio test -e esp32-s3-relay-1ch -f test_system_task_target
//
// The esp32 env does not build src/ for tests (test_build_src is off), so the
// sources under test are compiled into this file, and logger_log is stubbed.
// The watchdog registry (system_watch + system_monitor, ISS-005) is the real
// one; the monitor task is never started, so the health calls it would make
// are stubbed. Its static table (gTable) is visible here and checked directly.

#include <Arduino.h>
#include <unity.h>

#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>
#include <esp_heap_caps.h>

#include "../../src/system_task_fsm.cpp"
#include "../../src/system_task.cpp"
#undef MODULE
#include "../../src/system_watch.cpp"
#include "../../src/system_monitor.cpp"

// Logger stub: keeps the test independent of logger_init / Serial routing.
void logger_log(log_level_t, const char*, const char*, ...) {}

// Health stubs: only the (not started) monitor task calls them.
void system_health_tick(uint64_t) {}
void system_restart(system_restart_cause_t, const char*) {
  for (;;) vTaskDelay(portMAX_DELAY);
}

#define CYCLES 500
#define STOP_TIMEOUT_MS 2000
#define QUEUE_WAIT_MS 20      // (c) queue timeout, <= 1000 ms
#define HEAP_SLACK_BYTES 2048 // allowed drift in free heap after all cycles

static system_task_t gT;
static QueueHandle_t gQ = NULL;
static volatile uint32_t gEntered = 0;
static volatile sys_status_t gSelfStop = SYS_OK;
static volatile bool gIgnoreStop = false;

// ------------------------------------------------------------ task bodies

// (a) returns at once: the helper entry must end the task.
static void task_return_now(void*) { gEntered = gEntered + 1; }

// (b) blocks in the interruptible sleep.
static void task_wait(void*) {
  gEntered = gEntered + 1;
  while (system_task_wait(&gT, portMAX_DELAY)) {
  }
}

// (c) blocks on a queue with a short timeout.
static void task_queue(void*) {
  gEntered = gEntered + 1;
  uint32_t v;
  while (system_task_should_run(&gT)) {
    (void)xQueueReceive(gQ, &v, pdMS_TO_TICKS(QUEUE_WAIT_MS));
  }
}

// (d) leaves through system_task_exit() from a nested call.
static volatile bool gExitReturned = false;
static void deep_exit(int depth) {
  if (depth > 0) {
    deep_exit(depth - 1);
    return;
  }
  system_task_exit(&gT);
  gExitReturned = true;  // never reached; checked by the controller
}
static void task_exit_inside(void*) {
  gEntered = gEntered + 1;
  (void)system_task_wait(&gT, pdMS_TO_TICKS(1));
  deep_exit(3);
  gExitReturned = true;  // never reached
}

// Calls its own stop() first thing: must be refused, not deadlock.
static void task_self_stop(void*) {
  gSelfStop = system_task_stop(&gT, 100);
  gEntered = gEntered + 1;
  while (system_task_wait(&gT, portMAX_DELAY)) {
  }
}

// Ignores the stop request while gIgnoreStop is set.
static void task_stubborn(void*) {
  gEntered = gEntered + 1;
  while (system_task_should_run(&gT) || gIgnoreStop) {
    vTaskDelay(pdMS_TO_TICKS(10));
  }
}

// ------------------------------------------------------------ helpers

static UBaseType_t gTasksBefore;
static size_t gHeapBefore;

static void settle(void) {
  vTaskDelay(pdMS_TO_TICKS(50));  // let the idle tasks free deleted TCBs/stacks
}

static void snapshot(void) {
  settle();
  gTasksBefore = uxTaskGetNumberOfTasks();
  gHeapBefore = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
}

static void assert_no_leak(void) {
  settle();
  TEST_ASSERT_EQUAL_UINT32(gTasksBefore, uxTaskGetNumberOfTasks());
  size_t heapAfter = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
  TEST_ASSERT_TRUE_MESSAGE(heapAfter + HEAP_SLACK_BYTES >= gHeapBefore, "internal heap shrank");
}

static void run_cycles(TaskFunction_t fn) {
  snapshot();
  gEntered = 0;
  for (int i = 0; i < CYCLES; i++) {
    BaseType_t core = (BaseType_t)(i & 1);  // alternate cores to exercise cross-core paths
    TEST_ASSERT_EQUAL(SYS_OK, system_task_start(&gT, fn, "lc_test", 4096, 5, core, NULL));
    // A second start is refused while the first task is not collected yet.
    TEST_ASSERT_EQUAL(SYS_ERR_INVALID_STATE, system_task_start(&gT, fn, "lc_test", 4096, 5, core, NULL));
    TEST_ASSERT_EQUAL(SYS_OK, system_task_stop(&gT, STOP_TIMEOUT_MS));
    TEST_ASSERT_EQUAL(SYSTEM_TASK_PHASE_IDLE, system_task_phase(&gT));
    TEST_ASSERT_FALSE(system_task_is_alive(&gT));
    TEST_ASSERT_NULL(system_task_handle(&gT));
    if ((i & 15) == 0) vTaskDelay(1);  // give idle a chance to free deleted tasks
  }
  assert_no_leak();
}

// ------------------------------------------------------------ tests

void setUp(void) {}
static system_task_t gCtl;            // watched controller (watchdog tests)
static volatile bool gStall = false;  // task_stalled spins while set

void tearDown(void) {
  gIgnoreStop = false;
  gStall = false;
  (void)system_task_stop(&gT, STOP_TIMEOUT_MS);
  (void)system_task_stop(&gCtl, STOP_TIMEOUT_MS);
  (void)system_task_set_watch(&gT, 0u);
}

void test_cycles_task_returns_immediately(void) { run_cycles(task_return_now); }
void test_cycles_task_blocks_in_wait(void) {
  run_cycles(task_wait);
  // stop() may run before the task was scheduled; most cycles must have entered.
  TEST_ASSERT_TRUE(gEntered > 0);
}
void test_cycles_task_blocks_on_queue(void) { run_cycles(task_queue); }
void test_cycles_task_exits_from_inside(void) {
  gExitReturned = false;
  run_cycles(task_exit_inside);
  TEST_ASSERT_FALSE_MESSAGE(gExitReturned, "system_task_exit returned");
}

void test_wait_returns_early_on_stop(void) {
  TEST_ASSERT_EQUAL(SYS_OK, system_task_start(&gT, task_wait, "lc_test", 4096, 5, 1, NULL));
  vTaskDelay(pdMS_TO_TICKS(20));
  uint32_t t0 = millis();
  TEST_ASSERT_EQUAL(SYS_OK, system_task_stop(&gT, STOP_TIMEOUT_MS));
  TEST_ASSERT_TRUE_MESSAGE(millis() - t0 < 50, "stop did not interrupt system_task_wait");
}

void test_self_stop_refused(void) {
  gSelfStop = SYS_OK;
  gEntered = 0;
  TEST_ASSERT_EQUAL(SYS_OK, system_task_start(&gT, task_self_stop, "lc_test", 4096, 5, 0, NULL));
  while (gEntered == 0) vTaskDelay(1);
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_STATE, gSelfStop);
  TEST_ASSERT_EQUAL(SYSTEM_TASK_PHASE_RUNNING, system_task_phase(&gT));
  TEST_ASSERT_EQUAL(SYS_OK, system_task_stop(&gT, STOP_TIMEOUT_MS));
}

void test_stop_timeout_then_retry(void) {
  snapshot();
  gIgnoreStop = true;
  gEntered = 0;
  TEST_ASSERT_EQUAL(SYS_OK, system_task_start(&gT, task_stubborn, "lc_test", 4096, 5, 1, NULL));
  while (gEntered == 0) vTaskDelay(1);
  TEST_ASSERT_EQUAL(SYS_ERR_TIMEOUT, system_task_stop(&gT, 50));
  TEST_ASSERT_EQUAL(SYSTEM_TASK_PHASE_STOPPING, system_task_phase(&gT));
  TEST_ASSERT_TRUE(system_task_is_alive(&gT));
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_STATE, system_task_start(&gT, task_wait, "lc_test", 4096, 5, 1, NULL));
  gIgnoreStop = false;
  TEST_ASSERT_EQUAL(SYS_OK, system_task_stop(&gT, STOP_TIMEOUT_MS));
  TEST_ASSERT_EQUAL(SYSTEM_TASK_PHASE_IDLE, system_task_phase(&gT));
  TEST_ASSERT_EQUAL(SYS_OK, system_task_start(&gT, task_wait, "lc_test", 4096, 5, 1, NULL));
  TEST_ASSERT_EQUAL(SYS_OK, system_task_stop(&gT, STOP_TIMEOUT_MS));
  assert_no_leak();
}

void test_stop_when_idle_is_ok(void) {
  TEST_ASSERT_EQUAL(SYS_OK, system_task_stop(&gT, STOP_TIMEOUT_MS));
}

void test_huge_timeout_is_clamped(void) {
  TEST_ASSERT_EQUAL(SYS_OK, system_task_start(&gT, task_wait, "lc_test", 4096, 5, 1, NULL));
  TEST_ASSERT_EQUAL(SYS_OK, system_task_stop(&gT, 0xFFFFFFFFu));
}

void test_invalid_args(void) {
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, system_task_start(NULL, task_wait, "x", 4096, 5, 1, NULL));
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, system_task_start(&gT, NULL, "x", 4096, 5, 1, NULL));
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, system_task_start(&gT, task_wait, "x", 100, 5, 1, NULL));
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, system_task_start(&gT, task_wait, "x", 4096, 5, 2, NULL));
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_STATE, system_task_init(&gT));
  TEST_ASSERT_EQUAL(SYSTEM_TASK_PHASE_IDLE, system_task_phase(&gT));
}

// ------------------------------------------------------------ watchdog (ISS-005)

static uint8_t watch_count(void) {
  system_monitor_status_t s;
  system_monitor_get_status(&s);
  return s.watchCount;
}

// A watched task is registered while it runs and removed when it exits,
// whatever way it ends; 500 cycles leave no entry behind.
void test_watch_registered_while_alive_and_removed_on_exit(void) {
  TEST_ASSERT_EQUAL(SYS_OK, system_task_set_watch(&gT, 5000u));
  gEntered = 0;
  TEST_ASSERT_EQUAL(SYS_OK, system_task_start(&gT, task_wait, "lc_watch", 4096, 5, 1, NULL));
  while (gEntered == 0) vTaskDelay(1);
  TEST_ASSERT_EQUAL(1, watch_count());
  TEST_ASSERT_EQUAL(SYS_OK, system_task_stop(&gT, STOP_TIMEOUT_MS));
  TEST_ASSERT_EQUAL(0, watch_count());

  run_cycles(task_wait);
  TEST_ASSERT_EQUAL(0, watch_count());
  run_cycles(task_exit_inside);
  TEST_ASSERT_EQUAL(0, watch_count());
  TEST_ASSERT_EQUAL(SYS_OK, system_task_set_watch(&gT, 0u));
}

// Budget used by the watchdog tests: the smallest one the monitor accepts.
#define WATCH_BUDGET_MS SYSTEM_WATCH_MIN_BUDGET_MS

static bool any_overdue(system_watch_report_t* r) {
  portENTER_CRITICAL(&gMux);
  bool overdue = system_watch_check(&gTable, now_ms(), r);
  portEXIT_CRITICAL(&gMux);
  return overdue;
}

// Samples every 100 ms for durationMs (or until *done); fails on any overdue entry.
static void assert_never_overdue(uint32_t durationMs, volatile bool* done, const char* msg) {
  uint32_t t0 = millis();
  while (millis() - t0 < durationMs && (done == NULL || !*done)) {
    vTaskDelay(pdMS_TO_TICKS(100));
    TEST_ASSERT_FALSE_MESSAGE(any_overdue(NULL), msg);
  }
}

void test_watch_budget_limits(void) {
  system_watch_id_t id = 5u;
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, system_task_set_watch(&gT, SYSTEM_WATCH_MIN_BUDGET_MS - 1u));
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, system_monitor_watch("x", SYSTEM_WATCH_MIN_BUDGET_MS - 1u, &id));
  TEST_ASSERT_EQUAL(SYSTEM_WATCH_ID_NONE, id);
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, system_monitor_watch_self("x", 100u));
  TEST_ASSERT_EQUAL(0, watch_count());
}

// system_task_wait(portMAX_DELAY) beats between 1 s slices: 7 s of sleep never
// make a 3 s budget overdue.
void test_watch_long_wait_beats_between_slices(void) {
  TEST_ASSERT_EQUAL(SYS_OK, system_task_set_watch(&gT, WATCH_BUDGET_MS));
  gEntered = 0;
  TEST_ASSERT_EQUAL(SYS_OK, system_task_start(&gT, task_wait, "lc_watch", 4096, 5, 1, NULL));
  while (gEntered == 0) vTaskDelay(1);
  assert_never_overdue(7000u, NULL, "watched task in system_task_wait became overdue");
  TEST_ASSERT_EQUAL(SYS_OK, system_task_stop(&gT, STOP_TIMEOUT_MS));
}

// (b) A finite wait longer than the budget returns after its full time (not
// after the first slice) and is never overdue meanwhile.
static volatile bool gWaitDone = false;
static volatile bool gWaitResult = false;
static volatile uint32_t gWaitMs = 0;
static void task_finite_wait(void*) {
  gEntered = gEntered + 1;
  uint32_t t0 = millis();
  gWaitResult = system_task_wait(&gT, pdMS_TO_TICKS(5000));
  gWaitMs = millis() - t0;
  gWaitDone = true;
  while (system_task_wait(&gT, portMAX_DELAY)) {
  }
}

void test_watch_finite_wait_runs_full_time_and_beats(void) {
  TEST_ASSERT_EQUAL(SYS_OK, system_task_set_watch(&gT, WATCH_BUDGET_MS));
  gWaitDone = false;
  gEntered = 0;
  TEST_ASSERT_EQUAL(SYS_OK, system_task_start(&gT, task_finite_wait, "lc_wait", 4096, 5, 1, NULL));
  assert_never_overdue(7000u, &gWaitDone, "finite wait became overdue");
  TEST_ASSERT_TRUE_MESSAGE(gWaitDone, "wait(5000) did not return within 7 s");
  TEST_ASSERT_TRUE(gWaitResult);  // no stop: still running
  TEST_ASSERT_TRUE_MESSAGE(gWaitMs >= 4990u && gWaitMs <= 5300u, "wait(5000) did not last ~5 s");
  TEST_ASSERT_EQUAL(SYS_OK, system_task_stop(&gT, STOP_TIMEOUT_MS));
}

// (a) A watched controller blocked in system_task_stop() on a stubborn task
// for twice its budget is never overdue: stop beats the caller between slices.
static volatile bool gCtlDone = false;
static volatile sys_status_t gCtlResult = SYS_OK;
static void task_controller(void*) {
  gCtlResult = system_task_stop(&gT, 2u * WATCH_BUDGET_MS);
  gCtlDone = true;
  while (system_task_wait(&gCtl, portMAX_DELAY)) {
  }
}

void test_watch_stop_beats_the_caller(void) {
  TEST_ASSERT_EQUAL(SYS_OK, system_task_set_watch(&gT, 0u));  // only the controller is watched
  TEST_ASSERT_EQUAL(SYS_OK, system_task_set_watch(&gCtl, WATCH_BUDGET_MS));
  gIgnoreStop = true;
  gEntered = 0;
  TEST_ASSERT_EQUAL(SYS_OK, system_task_start(&gT, task_stubborn, "lc_stubborn", 4096, 5, 1, NULL));
  while (gEntered == 0) vTaskDelay(1);

  gCtlDone = false;
  TEST_ASSERT_EQUAL(SYS_OK, system_task_start(&gCtl, task_controller, "lc_ctl", 4096, 5, 0, NULL));
  assert_never_overdue(2u * WATCH_BUDGET_MS + 1500u, &gCtlDone, "controller in system_task_stop became overdue");
  TEST_ASSERT_TRUE_MESSAGE(gCtlDone, "controller stop did not return");
  TEST_ASSERT_EQUAL(SYS_ERR_TIMEOUT, gCtlResult);
  TEST_ASSERT_EQUAL(1, watch_count());  // the controller

  gIgnoreStop = false;
  TEST_ASSERT_EQUAL(SYS_OK, system_task_stop(&gT, STOP_TIMEOUT_MS));
  TEST_ASSERT_EQUAL(SYS_OK, system_task_stop(&gCtl, STOP_TIMEOUT_MS));
  TEST_ASSERT_EQUAL(0, watch_count());
}

// (c) should_run(&gT) from another task does not beat gT's stalled entry.
static void task_stalled(void*) {
  gEntered = gEntered + 1;
  while (gStall) vTaskDelay(pdMS_TO_TICKS(10));  // no helper call: no beat
  while (system_task_wait(&gT, portMAX_DELAY)) {
  }
}

void test_watch_foreign_should_run_does_not_beat(void) {
  TEST_ASSERT_EQUAL(SYS_OK, system_task_set_watch(&gT, WATCH_BUDGET_MS));
  gStall = true;
  gEntered = 0;
  TEST_ASSERT_EQUAL(SYS_OK, system_task_start(&gT, task_stalled, "lc_stall", 4096, 5, 1, NULL));
  while (gEntered == 0) vTaskDelay(1);
  uint32_t t0 = millis();
  while (millis() - t0 < WATCH_BUDGET_MS + 500u) {
    TEST_ASSERT_TRUE(system_task_should_run(&gT));  // foreign caller: must not beat
    system_task_beat(&gT);                          // same rule
    vTaskDelay(pdMS_TO_TICKS(10));
  }
  system_watch_report_t r;
  TEST_ASSERT_TRUE_MESSAGE(any_overdue(&r), "foreign should_run kept the stalled entry alive");
  TEST_ASSERT_EQUAL_STRING("lc_stall", r.name);
  gStall = false;
  TEST_ASSERT_EQUAL(SYS_OK, system_task_stop(&gT, STOP_TIMEOUT_MS));
  TEST_ASSERT_EQUAL(0, watch_count());
}

// An owner-less entry that is not beaten becomes overdue after its budget.
void test_watch_stalled_entry_is_overdue(void) {
  system_watch_id_t id;
  TEST_ASSERT_EQUAL(SYS_OK, system_monitor_watch("lc_anon", WATCH_BUDGET_MS, &id));
  vTaskDelay(pdMS_TO_TICKS(WATCH_BUDGET_MS + 200u));
  system_watch_report_t r;
  TEST_ASSERT_TRUE(any_overdue(&r));
  TEST_ASSERT_EQUAL_STRING("lc_anon", r.name);
  TEST_ASSERT_EQUAL(SYS_OK, system_monitor_unwatch(id));
  TEST_ASSERT_EQUAL(0, watch_count());
}

void setup() {
  delay(2000);  // let the USB-CDC host attach
  gQ = xQueueCreate(4, sizeof(uint32_t));
  system_task_init(&gT);
  system_task_init(&gCtl);

  UNITY_BEGIN();
  RUN_TEST(test_invalid_args);
  RUN_TEST(test_stop_when_idle_is_ok);
  RUN_TEST(test_wait_returns_early_on_stop);
  RUN_TEST(test_self_stop_refused);
  RUN_TEST(test_stop_timeout_then_retry);
  RUN_TEST(test_huge_timeout_is_clamped);
  RUN_TEST(test_cycles_task_returns_immediately);
  RUN_TEST(test_cycles_task_blocks_in_wait);
  RUN_TEST(test_cycles_task_blocks_on_queue);
  RUN_TEST(test_cycles_task_exits_from_inside);
  RUN_TEST(test_watch_registered_while_alive_and_removed_on_exit);
  RUN_TEST(test_watch_budget_limits);
  RUN_TEST(test_watch_long_wait_beats_between_slices);
  RUN_TEST(test_watch_finite_wait_runs_full_time_and_beats);
  RUN_TEST(test_watch_stop_beats_the_caller);
  RUN_TEST(test_watch_foreign_should_run_does_not_beat);
  RUN_TEST(test_watch_stalled_entry_is_overdue);
  UNITY_END();
}

void loop() { vTaskDelay(pdMS_TO_TICKS(1000)); }
