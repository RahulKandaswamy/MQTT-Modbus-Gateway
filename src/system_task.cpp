#include "system_task.h"

#include "logger.h"
#include "system_monitor.h"

#define MODULE "SYS-TASK"

/* FreeRTOS adapter for the task lifecycle rules in include/system_task_fsm.h.
 * Every fsm/handle/fn/arg access happens inside t->lock. */

static_assert(SYSTEM_TASK_MAX_PRIORITY == (unsigned)(configMAX_PRIORITIES - 1),
              "SYSTEM_TASK_MAX_PRIORITY must match configMAX_PRIORITIES - 1");

/* Entry of every helper task. Records the task's own handle before the service
 * code runs (so a stop() from inside the task is always detected), runs the
 * service function, and ends the task if that function returns. */
static void system_task_entry(void* param) {
  system_task_t* t = (system_task_t*)param;
  TaskHandle_t self = xTaskGetCurrentTaskHandle();

  portENTER_CRITICAL(&t->lock);
  if (t->fsm.alive) t->handle = self;
  TaskFunction_t fn = t->fn;
  void* arg = t->arg;
  uint32_t watchMs = t->watchBudgetMs;
  portEXIT_CRITICAL(&t->lock);

  /* Watched from before the service code runs until system_task_exit(). */
  if (watchMs > 0u) {
    sys_status_t st = system_monitor_watch_self(t->name, watchMs);
    if (st != SYS_OK && !t->watchFailLogged) {
      t->watchFailLogged = true;
      LOG_WARN(MODULE, "%s: not watched (%d), runs without software watchdog", t->name, (int)st);
    }
  }

  if (fn != NULL) fn(arg);
  system_task_exit(t); /* not reached if fn called system_task_exit() itself */
}

sys_status_t system_task_init(system_task_t* t) {
  if (t == NULL) return SYS_ERR_INVALID_PARAM;
  if (t->initialized) return SYS_ERR_INVALID_STATE;

  portMUX_TYPE unlocked = portMUX_INITIALIZER_UNLOCKED;
  t->lock = unlocked;
  system_task_fsm_reset(&t->fsm);
  t->handle = NULL;
  t->fn = NULL;
  t->arg = NULL;
  t->name = "";
  t->watchBudgetMs = 0u;
  t->watchFailLogged = false;
  /* Static creation cannot fail with a valid buffer; both start empty. */
  t->exited = xSemaphoreCreateBinaryStatic(&t->exitedBuf);
  t->wake = xSemaphoreCreateBinaryStatic(&t->wakeBuf);
  if (t->exited == NULL || t->wake == NULL) return SYS_ERR_FAIL;
  t->initialized = true;
  return SYS_OK;
}

sys_status_t system_task_start(system_task_t* t, TaskFunction_t fn, const char* name,
                               uint32_t stackBytes, UBaseType_t priority, BaseType_t core,
                               void* arg) {
  if (t == NULL || fn == NULL) return SYS_ERR_INVALID_PARAM;
  sys_status_t st = system_task_check_params(name, stackBytes, (uint32_t)priority, (int32_t)core);
  if (st != SYS_OK) return st;
  if (!t->initialized) return SYS_ERR_INVALID_STATE;

  portENTER_CRITICAL(&t->lock);
  st = system_task_fsm_start(&t->fsm);
  if (st == SYS_OK) {
    t->fn = fn;
    t->arg = arg;
    t->handle = NULL;
  }
  portEXIT_CRITICAL(&t->lock);
  if (st != SYS_OK) {
    LOG_WARN(MODULE, "%s: start refused, phase %s", name, system_task_phase_name(system_task_phase(t)));
    return st;
  }

  /* No task of this object is alive now: drop leftover signals (a late exit
   * give, a wake from the previous stop) so they cannot satisfy the new ones. */
  (void)xSemaphoreTake(t->exited, 0);
  (void)xSemaphoreTake(t->wake, 0);
  t->name = name;

  /* The new task records its own handle in system_task_entry(). */
  if (xTaskCreatePinnedToCore(system_task_entry, name, stackBytes, t, priority, NULL, core) != pdPASS) {
    portENTER_CRITICAL(&t->lock);
    system_task_fsm_start_failed(&t->fsm);
    t->fn = NULL;
    t->arg = NULL;
    portEXIT_CRITICAL(&t->lock);
    LOG_ERROR(MODULE, "%s: task creation failed", name);
    return SYS_ERR_NO_MEMORY;
  }
  return SYS_OK;
}

sys_status_t system_task_stop(system_task_t* t, uint32_t timeoutMs) {
  if (t == NULL) return SYS_ERR_INVALID_PARAM;
  if (!t->initialized) return SYS_ERR_INVALID_STATE;
  if (timeoutMs > SYSTEM_TASK_MAX_STOP_TIMEOUT_MS) timeoutMs = SYSTEM_TASK_MAX_STOP_TIMEOUT_MS;

  bool mustWait = false;
  bool self = false;
  portENTER_CRITICAL(&t->lock);
  self = (t->handle != NULL && t->handle == xTaskGetCurrentTaskHandle());
  sys_status_t st = self ? SYS_ERR_INVALID_STATE : system_task_fsm_stop_begin(&t->fsm, &mustWait);
  portEXIT_CRITICAL(&t->lock);
  if (self) {
    LOG_ERROR(MODULE, "%s: stop called from the task itself", t->name);
    return st;
  }
  if (st != SYS_OK || !mustWait) return st;

  (void)xSemaphoreGive(t->wake);

  /* alive is the truth; the semaphore only wakes us. Loop so that a stray
   * give cannot end the wait while the task is still alive. Slices of at most
   * SYSTEM_TASK_WAIT_SLICE_MS: the caller (the supervisor) beats its own
   * watchdog entry between them, so a bounded stop does not trip it. */
  const TickType_t budget = pdMS_TO_TICKS(timeoutMs);
  const TickType_t maxSlice = pdMS_TO_TICKS(SYSTEM_TASK_WAIT_SLICE_MS);
  const TickType_t startTick = xTaskGetTickCount();
  for (;;) {
    system_monitor_beat_self();
    portENTER_CRITICAL(&t->lock);
    bool alive = t->fsm.alive;
    portEXIT_CRITICAL(&t->lock);
    if (!alive) break;
    TickType_t elapsed = xTaskGetTickCount() - startTick;
    if (elapsed >= budget) break;
    TickType_t slice = (TickType_t)system_task_wait_slice((uint32_t)(budget - elapsed), false, (uint32_t)maxSlice);
    (void)xSemaphoreTake(t->exited, slice);
  }

  portENTER_CRITICAL(&t->lock);
  st = system_task_fsm_stop_end(&t->fsm);
  portEXIT_CRITICAL(&t->lock);
  if (st == SYS_ERR_TIMEOUT) {
    LOG_WARN(MODULE, "%s: task did not exit within %lu ms", t->name, (unsigned long)timeoutMs);
  }
  return st;
}

sys_status_t system_task_set_watch(system_task_t* t, uint32_t budgetMs) {
  if (t == NULL || system_task_check_watch_budget(budgetMs) != SYS_OK) return SYS_ERR_INVALID_PARAM;
  if (!t->initialized) return SYS_ERR_INVALID_STATE;
  portENTER_CRITICAL(&t->lock);
  t->watchBudgetMs = budgetMs;
  portEXIT_CRITICAL(&t->lock);
  return SYS_OK;
}

/* true if the caller is t's live task. Under t->lock (caller holds it). */
static bool is_own_task_locked(const system_task_t* t) {
  return t->handle != NULL && t->handle == xTaskGetCurrentTaskHandle();
}

bool system_task_should_run(system_task_t* t) {
  if (t == NULL || !t->initialized) return false;
  portENTER_CRITICAL(&t->lock);
  bool run = t->fsm.run;
  bool own = is_own_task_locked(t);
  portEXIT_CRITICAL(&t->lock);
  /* Progress of t's own task only. Any other caller (a library task deciding
   * whether to queue, another service asking whether this one accepts work,
   * e.g. mqtt_accepting()) beats nothing, not even its own entry: asking about
   * another task is no proof of one's own progress. */
  if (own) system_monitor_beat_self();
  return run;
}

bool system_task_wait(system_task_t* t, TickType_t ticks) {
  if (t == NULL || !t->initialized) return false;
  const bool forever = (ticks == portMAX_DELAY);
  const TickType_t maxSlice = pdMS_TO_TICKS(SYSTEM_TASK_WAIT_SLICE_MS);
  const TickType_t startTick = xTaskGetTickCount();
  /* should_run() beats between slices. A take that succeeds is stop()'s wake
   * (start() drains leftovers), so the wait ends there. */
  while (system_task_should_run(t)) {
    TickType_t elapsed = xTaskGetTickCount() - startTick;
    uint32_t remaining = (elapsed >= ticks) ? 0u : (uint32_t)(ticks - elapsed);
    TickType_t slice = (TickType_t)system_task_wait_slice(remaining, forever, (uint32_t)maxSlice);
    if (slice == 0) break;
    if (xSemaphoreTake(t->wake, slice) == pdTRUE) break;
  }
  return system_task_should_run(t);
}

void system_task_beat(system_task_t* t) {
  if (t == NULL || !t->initialized) return;
  portENTER_CRITICAL(&t->lock);
  bool own = is_own_task_locked(t);
  portEXIT_CRITICAL(&t->lock);
  if (own) system_monitor_beat_self();
}

void system_task_exit(system_task_t* t) {
  /* Remove the caller's watchdog entries before anything else: after
   * vTaskDelete its handle may be reused by a new task, which must not beat
   * (or be judged by) this entry. No-op for an unwatched task. */
  system_monitor_unwatch_self();
  if (t != NULL && t->initialized) {
    TaskHandle_t self = xTaskGetCurrentTaskHandle();
    /* Order matters: alive is cleared under the lock BEFORE the give. stop()
     * decides on alive (not on the semaphore), so when its wait wakes up the
     * flag is already false. Only the live task gives (a second exit report
     * is ignored), and it clears only its own handle. */
    portENTER_CRITICAL(&t->lock);
    bool wasAlive = (t->handle == NULL || t->handle == self) && system_task_fsm_on_exit(&t->fsm);
    if (t->handle == self) t->handle = NULL;
    portEXIT_CRITICAL(&t->lock);
    if (wasAlive) (void)xSemaphoreGive(t->exited);
  }
  vTaskDelete(NULL);
}

system_task_phase_t system_task_phase(system_task_t* t) {
  if (t == NULL || !t->initialized) return SYSTEM_TASK_PHASE_IDLE;
  portENTER_CRITICAL(&t->lock);
  system_task_phase_t p = t->fsm.phase;
  portEXIT_CRITICAL(&t->lock);
  return p;
}

bool system_task_is_alive(system_task_t* t) {
  if (t == NULL || !t->initialized) return false;
  portENTER_CRITICAL(&t->lock);
  bool alive = t->fsm.alive;
  portEXIT_CRITICAL(&t->lock);
  return alive;
}

TaskHandle_t system_task_handle(system_task_t* t) {
  if (t == NULL || !t->initialized) return NULL;
  portENTER_CRITICAL(&t->lock);
  TaskHandle_t h = t->handle;
  portEXIT_CRITICAL(&t->lock);
  return h;
}
