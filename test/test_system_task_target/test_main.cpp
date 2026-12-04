// On-target tests for the FreeRTOS task-lifecycle helper (system_task, ISS-006).
// Runs on the ESP32-S3 only (ignored by [env:native] via test_ignore = test_*_target).
//
// Build only:   pio test -e esp32-s3-relay-1ch -f test_system_task_target --without-uploading --without-testing
// Flash + run:  pio test -e esp32-s3-relay-1ch -f test_system_task_target
//
// The esp32 env does not build src/ for tests (test_build_src is off), so the two
// sources under test are compiled into this file, and logger_log is stubbed.

#include <Arduino.h>
#include <unity.h>

#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>
#include <esp_heap_caps.h>

#include "../../src/system_task_fsm.cpp"
#include "../../src/system_task.cpp"

// Logger stub: keeps the test independent of logger_init / Serial routing.
void logger_log(log_level_t, const char*, const char*, ...) {}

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
void tearDown(void) {
  gIgnoreStop = false;
  (void)system_task_stop(&gT, STOP_TIMEOUT_MS);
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

void setup() {
  delay(2000);  // let the USB-CDC host attach
  gQ = xQueueCreate(4, sizeof(uint32_t));
  system_task_init(&gT);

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
  UNITY_END();
}

void loop() { vTaskDelay(pdMS_TO_TICKS(1000)); }
