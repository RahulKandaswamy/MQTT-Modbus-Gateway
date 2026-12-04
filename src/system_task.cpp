#include "system_task.h"

#include "logger.h"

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
  portEXIT_CRITICAL(&t->lock);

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
   * give cannot end the wait while the task is still alive. */
  const TickType_t budget = pdMS_TO_TICKS(timeoutMs);
  const TickType_t startTick = xTaskGetTickCount();
  for (;;) {
    portENTER_CRITICAL(&t->lock);
    bool alive = t->fsm.alive;
    portEXIT_CRITICAL(&t->lock);
    if (!alive) break;
    TickType_t elapsed = xTaskGetTickCount() - startTick;
    if (elapsed >= budget) break;
    (void)xSemaphoreTake(t->exited, budget - elapsed);
  }

  portENTER_CRITICAL(&t->lock);
  st = system_task_fsm_stop_end(&t->fsm);
  portEXIT_CRITICAL(&t->lock);
  if (st == SYS_ERR_TIMEOUT) {
    LOG_WARN(MODULE, "%s: task did not exit within %lu ms", t->name, (unsigned long)timeoutMs);
  }
  return st;
}

bool system_task_should_run(system_task_t* t) {
  if (t == NULL || !t->initialized) return false;
  portENTER_CRITICAL(&t->lock);
  bool run = t->fsm.run;
  portEXIT_CRITICAL(&t->lock);
  return run;
}

bool system_task_wait(system_task_t* t, TickType_t ticks) {
  if (t == NULL || !t->initialized) return false;
  if (system_task_should_run(t)) {
    (void)xSemaphoreTake(t->wake, ticks);
  }
  return system_task_should_run(t);
}

void system_task_exit(system_task_t* t) {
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
