#include "system_task_fsm.h"

#include <stddef.h>

#include "system_watch.h"

/* Lifecycle rules: see include/system_task_fsm.h. Pure logic, host-tested in
 * test/test_system_task. */

void system_task_fsm_reset(system_task_fsm_t* fsm) {
  if (fsm == NULL) return;
  fsm->phase = SYSTEM_TASK_PHASE_IDLE;
  fsm->run = false;
  fsm->alive = false;
}

sys_status_t system_task_fsm_start(system_task_fsm_t* fsm) {
  if (fsm == NULL) return SYS_ERR_INVALID_PARAM;
  if (fsm->phase != SYSTEM_TASK_PHASE_IDLE || fsm->alive) return SYS_ERR_INVALID_STATE;
  fsm->phase = SYSTEM_TASK_PHASE_RUNNING;
  fsm->run = true;
  fsm->alive = true;
  return SYS_OK;
}

void system_task_fsm_start_failed(system_task_fsm_t* fsm) {
  if (fsm == NULL || fsm->phase != SYSTEM_TASK_PHASE_RUNNING) return;
  fsm->phase = SYSTEM_TASK_PHASE_IDLE;
  fsm->run = false;
  fsm->alive = false;
}

sys_status_t system_task_fsm_stop_begin(system_task_fsm_t* fsm, bool* mustWait) {
  if (fsm == NULL || mustWait == NULL) return SYS_ERR_INVALID_PARAM;
  switch (fsm->phase) {
    case SYSTEM_TASK_PHASE_RUNNING:
      fsm->phase = SYSTEM_TASK_PHASE_STOPPING;
      fsm->run = false;
      *mustWait = true;
      return SYS_OK;
    case SYSTEM_TASK_PHASE_STOPPING:
      fsm->run = false;
      *mustWait = true;
      return SYS_OK;
    case SYSTEM_TASK_PHASE_IDLE:
    default:
      *mustWait = false;
      return SYS_OK;
  }
}

bool system_task_fsm_on_exit(system_task_fsm_t* fsm) {
  if (fsm == NULL || !fsm->alive) return false;
  fsm->alive = false;
  fsm->run = false;
  return true;
}

sys_status_t system_task_fsm_stop_end(system_task_fsm_t* fsm) {
  if (fsm == NULL) return SYS_ERR_INVALID_PARAM;
  switch (fsm->phase) {
    case SYSTEM_TASK_PHASE_STOPPING:
      if (fsm->alive) return SYS_ERR_TIMEOUT;
      fsm->phase = SYSTEM_TASK_PHASE_IDLE;
      fsm->run = false;
      return SYS_OK;
    case SYSTEM_TASK_PHASE_IDLE:
      return SYS_OK;
    case SYSTEM_TASK_PHASE_RUNNING:
    default:
      return SYS_ERR_INVALID_STATE;
  }
}

sys_status_t system_task_check_params(const char* name, uint32_t stackBytes, uint32_t priority, int32_t core) {
  if (name == NULL || name[0] == '\0') return SYS_ERR_INVALID_PARAM;
  if (stackBytes < SYSTEM_TASK_MIN_STACK_BYTES || stackBytes > SYSTEM_TASK_MAX_STACK_BYTES) {
    return SYS_ERR_INVALID_PARAM;
  }
  if (priority < 1u || priority > SYSTEM_TASK_MAX_PRIORITY) return SYS_ERR_INVALID_PARAM;
  if (core != 0 && core != 1) return SYS_ERR_INVALID_PARAM;
  return SYS_OK;
}

sys_status_t system_task_check_watch_budget(uint32_t budgetMs) {
  if (budgetMs == 0u || system_watch_budget_ok(budgetMs)) return SYS_OK;
  return SYS_ERR_INVALID_PARAM;
}

uint32_t system_task_wait_slice(uint32_t remaining, bool forever, uint32_t maxSlice) {
  if (forever) return maxSlice;
  return remaining < maxSlice ? remaining : maxSlice;
}

const char* system_task_phase_name(system_task_phase_t phase) {
  switch (phase) {
    case SYSTEM_TASK_PHASE_IDLE:     return "idle";
    case SYSTEM_TASK_PHASE_RUNNING:  return "running";
    case SYSTEM_TASK_PHASE_STOPPING: return "stopping";
    default:                         return "unknown";
  }
}
