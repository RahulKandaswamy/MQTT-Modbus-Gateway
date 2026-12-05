#include "system_monitor.h"

#include <Arduino.h>
#include <esp_task_wdt.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <stdio.h>

#include "logger.h"
#include "system_health.h"
#include "system_task_fsm.h"

#define MODULE "MONITOR"

/* Target glue for the health monitor (ISS-005); decisions are in
 * system_watch.cpp (host-tested). Rules: include/system_monitor.h. */

/* Warn once when the monitor's stack headroom drops below this. */
#define MONITOR_STACK_WARN_BYTES 1024u

static_assert(sizeof(StackType_t) == 1, "ESP-IDF stack depth is in bytes");
static_assert(SYSTEM_WATCH_NAME_LEN == SYSTEM_HEALTH_DETAIL_LEN,
              "a watchdog restart note must hold the whole entry name");
static_assert(SYSTEM_WATCH_MIN_BUDGET_MS >= 2u * SYSTEM_TASK_WAIT_SLICE_MS + SYSTEM_MONITOR_PERIOD_MS,
              "minimum budget must cover one wait slice + one monitor period + jitter");

/* Registry and status: only under gMux (critical sections copy a few bytes;
 * nothing in them logs or blocks). Zero-initialised table = empty. */
static portMUX_TYPE gMux = portMUX_INITIALIZER_UNLOCKED;
static system_watch_table_t gTable;
static system_monitor_status_t gStatus;

/* setup() only. */
static bool gStartCalled = false;
static StaticTask_t gTaskBuf;
static StackType_t gStack[SYSTEM_MONITOR_STACK_BYTES];

static uint64_t now_ms(void){
  int64_t us = esp_timer_get_time();
  return us <= 0 ? 0u : (uint64_t)us / 1000u;
}

static unsigned long ms_ul(uint64_t ms){
  return ms > 0xFFFFFFFFull ? 0xFFFFFFFFul : (unsigned long)ms;
}

/* ------------------------------------------------------------ registry */

sys_status_t system_monitor_watch(const char* name, uint32_t budgetMs, system_watch_id_t* id){
  if(id != NULL) *id = SYSTEM_WATCH_ID_NONE;
  if(!system_watch_budget_ok(budgetMs)) return SYS_ERR_INVALID_PARAM;
  uint64_t now = now_ms();
  portENTER_CRITICAL(&gMux);
  sys_status_t st = system_watch_register(&gTable, name, budgetMs, NULL, now, id);
  portEXIT_CRITICAL(&gMux);
  return st;
}

sys_status_t system_monitor_beat(system_watch_id_t id){
  uint64_t now = now_ms();
  portENTER_CRITICAL(&gMux);
  sys_status_t st = system_watch_beat(&gTable, id, now);
  portEXIT_CRITICAL(&gMux);
  return st;
}

sys_status_t system_monitor_unwatch(system_watch_id_t id){
  portENTER_CRITICAL(&gMux);
  sys_status_t st = system_watch_unregister(&gTable, id);
  portEXIT_CRITICAL(&gMux);
  return st;
}

sys_status_t system_monitor_watch_self(const char* name, uint32_t budgetMs){
  if(!system_watch_budget_ok(budgetMs)) return SYS_ERR_INVALID_PARAM;
  const void* self = xTaskGetCurrentTaskHandle();
  uint64_t now = now_ms();
  system_watch_id_t id;
  portENTER_CRITICAL(&gMux);
  sys_status_t st = system_watch_register(&gTable, name, budgetMs, self, now, &id);
  portEXIT_CRITICAL(&gMux);
  return st;
}

void system_monitor_beat_self(void){
  const void* self = xTaskGetCurrentTaskHandle();
  uint64_t now = now_ms();
  portENTER_CRITICAL(&gMux);
  (void)system_watch_beat_owner(&gTable, self, now);
  portEXIT_CRITICAL(&gMux);
}

void system_monitor_unwatch_self(void){
  const void* self = xTaskGetCurrentTaskHandle();
  portENTER_CRITICAL(&gMux);
  (void)system_watch_unregister_owner(&gTable, self);
  portEXIT_CRITICAL(&gMux);
}

void system_monitor_get_status(system_monitor_status_t* out){
  if(out == NULL) return;
  portENTER_CRITICAL(&gMux);
  *out = gStatus;
  out->watchCount = system_watch_count(&gTable);
  portEXIT_CRITICAL(&gMux);
}

bool system_monitor_find_task(const void* owner, system_watch_report_t* out){
  uint64_t now = now_ms();
  portENTER_CRITICAL(&gMux);
  bool found = system_watch_find_owner(&gTable, owner, now, out);
  portEXIT_CRITICAL(&gMux);
  return found;
}

bool system_monitor_entry_at(uint8_t slot, system_watch_report_t* out){
  uint64_t now = now_ms();
  portENTER_CRITICAL(&gMux);
  bool found = system_watch_entry_at(&gTable, slot, now, out);
  portEXIT_CRITICAL(&gMux);
  return found;
}

/* ------------------------------------------------------------ task */

/* Overdue entry: one line straight to Serial (not the logger: the stuck task
 * may hold its mutex; HWCDC writes give up after 100 ms), then the single
 * restart path, which writes the note and prints its own line. */
static void restart_overdue(const system_watch_report_t* r) __attribute__((noreturn));
static void restart_overdue(const system_watch_report_t* r){
  char line[128];
  int n = snprintf(line, sizeof(line), "[ERROR] [%s] Watchdog: '%s' no progress for %lu ms (budget %lu ms)\n",
                   MODULE, r->name, ms_ul(r->elapsedMs), (unsigned long)r->budgetMs);
  if(n > 0){
    size_t len = (size_t)n < sizeof(line) ? (size_t)n : sizeof(line) - 1;
    Serial.write((const uint8_t*)line, len);
  }
  system_restart(SYSTEM_RESTART_HEALTH_WATCHDOG, r->name);
}

static void monitorTask(void*){
  bool stackWarned = false;

  for(;;){
    vTaskDelay(pdMS_TO_TICKS(SYSTEM_MONITOR_PERIOD_MS));

    // Not subscribed (setup failed): ESP_ERR_NOT_FOUND, harmless.
    (void)esp_task_wdt_reset();

    system_health_tick(now_ms());  // may write NVS / log once; may restart (safe-mode retry)

    // Clock read after the tick, so a slow tick does not make entries look late.
    uint64_t now = now_ms();
    system_watch_report_t r;
    portENTER_CRITICAL(&gMux);
    bool overdue = system_watch_check(&gTable, now, &r);
    portEXIT_CRITICAL(&gMux);
    if(overdue) restart_overdue(&r);

    // Half-budget warnings: once per stall per entry, at most one per entry per pass.
    // Through the logger, which never blocks for long: it gives up after
    // LOGGER_LOCK_TIMEOUT_MS when its mutex is held (e.g. by the stalled task)
    // and counts the dropped line. Same for the lines system_health_tick() logs.
    for(uint32_t i = 0; i < SYSTEM_WATCH_MAX_ENTRIES; i++){
      portENTER_CRITICAL(&gMux);
      bool slow = system_watch_take_slow(&gTable, now, &r);
      portEXIT_CRITICAL(&gMux);
      if(!slow) break;
      LOG_WARN(MODULE, "'%s' no progress for %lu ms (budget %lu ms)",
               r.name, ms_ul(r.elapsedMs), (unsigned long)r.budgetMs);
    }

    UBaseType_t freeBytes = uxTaskGetStackHighWaterMark(NULL); // bytes on ESP-IDF
    portENTER_CRITICAL(&gMux);
    gStatus.stackMinFreeBytes = (uint32_t)freeBytes;
    portEXIT_CRITICAL(&gMux);
    if(!stackWarned && freeBytes < MONITOR_STACK_WARN_BYTES){
      LOG_WARN(MODULE, "Stack headroom low: %lu bytes", (unsigned long)freeBytes);
      stackWarned = true;
    }
  }
}

/* ------------------------------------------------------------ start */

sys_status_t system_monitor_start(void){
  if(gStartCalled){
    LOG_ERROR(MODULE, "Already started");
    return SYS_ERR_INVALID_STATE;
  }
  gStartCalled = true;

  // TWDT. The Arduino core (sdkconfig) initialises it at 5 s with panic and
  // subscribes IDLE0 only. On an initialised TWDT, IDF 4.4's esp_task_wdt_init()
  // only updates timeout and panic and returns ESP_OK (it never returns
  // ESP_ERR_INVALID_STATE there); on any error the TWDT keeps its 5 s setup,
  // which the 1 s monitor period still satisfies.
  esp_err_t errInit = esp_task_wdt_init(SYSTEM_HW_WDT_TIMEOUT_S, true);
  bool timeoutSet = (errInit == ESP_OK);

  // IDLE0: subscribed by IDF; checked here (INVALID_ARG = already subscribed)
  // so the log line and hwWdtOk are true statements. config_service's
  // lfs_format() removes it with disableCore0WDT() and re-adds it with
  // enableCore0WDT(); since it is subscribed before and after, that pair leaves
  // the setup consistent. IDLE1: after setup(), system_monitor_watch_idle1().
  esp_err_t errIdle0 = ESP_FAIL;
  TaskHandle_t idle0Handle = xTaskGetIdleTaskHandleForCPU(0);
  if(idle0Handle != NULL) errIdle0 = esp_task_wdt_add(idle0Handle);
  bool idle0 = (errIdle0 == ESP_OK || errIdle0 == ESP_ERR_INVALID_ARG);

  // The task starts at once on core 0. Until it is subscribed below, its
  // esp_task_wdt_reset() returns ESP_ERR_NOT_FOUND, which it ignores.
  TaskHandle_t h = xTaskCreateStaticPinnedToCore(monitorTask, "monitor", SYSTEM_MONITOR_STACK_BYTES, NULL,
                                                 SYSTEM_MONITOR_PRIORITY, gStack, &gTaskBuf, SYSTEM_MONITOR_CORE);
  if(h == NULL){  // static creation: only a bad parameter can fail
    LOG_ERROR(MODULE, "Task creation failed: no software watchdog");
    portENTER_CRITICAL(&gMux);
    gStatus.hwWdtTimeoutS = timeoutSet ? SYSTEM_HW_WDT_TIMEOUT_S : 0u;
    portEXIT_CRITICAL(&gMux);
    return SYS_ERR_FAIL;
  }

  esp_err_t errSelf = esp_task_wdt_add(h);
  bool self = (errSelf == ESP_OK);
  bool hwOk = timeoutSet && idle0 && self;

  portENTER_CRITICAL(&gMux);
  gStatus.started = true;
  gStatus.hwWdtOk = hwOk;
  gStatus.hwWdtTimeoutS = timeoutSet ? SYSTEM_HW_WDT_TIMEOUT_S : 0u;
  portEXIT_CRITICAL(&gMux);

  if(hwOk){
    LOG_INFO(MODULE, "Started (period %lu ms, hardware watchdog %lu s: monitor + IDLE0, IDLE1 after boot)",
             (unsigned long)SYSTEM_MONITOR_PERIOD_MS, (unsigned long)SYSTEM_HW_WDT_TIMEOUT_S);
  } else {
    // One WARN, not a boot fault: the software watchdog runs regardless.
    LOG_WARN(MODULE, "Started (period %lu ms); hardware watchdog incomplete: timeout %s, IDLE0 %s, monitor %s",
             (unsigned long)SYSTEM_MONITOR_PERIOD_MS,
             timeoutSet ? "ok" : esp_err_to_name(errInit),
             idle0 ? "ok" : (idle0Handle == NULL ? "no handle" : esp_err_to_name(errIdle0)),
             self ? "ok" : esp_err_to_name(errSelf));
  }
  return SYS_OK;
}

sys_status_t system_monitor_watch_idle1(void){
  TaskHandle_t idle1Handle = xTaskGetIdleTaskHandleForCPU(1);
  esp_err_t err = (idle1Handle == NULL) ? ESP_FAIL : esp_task_wdt_add(idle1Handle);
  bool ok = (err == ESP_OK || err == ESP_ERR_INVALID_ARG);  // INVALID_ARG: already subscribed
  portENTER_CRITICAL(&gMux);
  gStatus.idle1Watched = ok;
  portEXIT_CRITICAL(&gMux);
  if(!ok){
    LOG_WARN(MODULE, "IDLE1 hardware watchdog subscribe failed: %s",
             idle1Handle == NULL ? "no handle" : esp_err_to_name(err));
    return SYS_ERR_FAIL;
  }
  LOG_INFO(MODULE, "IDLE1 on the hardware watchdog");
  return SYS_OK;
}
