#ifndef SYSTEM_TASK_FSM_H
#define SYSTEM_TASK_FSM_H

/**
 * @file system_task_fsm.h
 * @brief Host-testable lifecycle decisions for a service task (ISS-006).
 *
 * No Arduino / FreeRTOS dependencies. include/system_task.h is the FreeRTOS
 * adapter that services use; it keeps one system_task_fsm_t per service and
 * calls these functions inside its critical section. Services do not call
 * this file directly.
 *
 * Phases (as seen by the controller that calls start/stop):
 *   IDLE      no task. start() is allowed.
 *   RUNNING   a task was started; stop() has not been requested. The task may
 *             already have ended on its own (alive == false); start() is still
 *             refused until stop() has collected it.
 *   STOPPING  stop() was requested and the task has not been seen to exit
 *             (stop timed out). The task may still be alive. start() is
 *             refused; a later stop() waits again.
 *
 * Flags:
 *   run    loop condition read by the task (system_task_should_run()).
 *   alive  set at start, cleared only by the task itself in system_task_exit().
 *          This is the truth about whether the task still runs; the "exited"
 *          semaphore in the adapter is only the wake-up for the waiting stop().
 *
 * Transitions:
 *   start           IDLE && !alive -> RUNNING, run = alive = true   (else INVALID_STATE)
 *   start_failed    RUNNING (task creation failed) -> IDLE, run = alive = false
 *   stop_begin      RUNNING -> STOPPING, run = false, must wait
 *                   STOPPING -> STOPPING, must wait (retry after a timeout)
 *                   IDLE -> IDLE, nothing to wait for (stop is idempotent: SYS_OK)
 *   on_exit         alive = run = false (called by the task). A second exit
 *                   report while not alive is a stale signal and is ignored.
 *   stop_end        STOPPING && !alive -> IDLE, SYS_OK
 *                   STOPPING &&  alive -> STOPPING, SYS_ERR_TIMEOUT
 *                   IDLE -> SYS_OK; RUNNING -> SYS_ERR_INVALID_STATE (no stop_begin)
 */

#include <stdbool.h>
#include <stdint.h>

#include "system_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
  SYSTEM_TASK_PHASE_IDLE = 900,
  SYSTEM_TASK_PHASE_RUNNING = 901,
  SYSTEM_TASK_PHASE_STOPPING = 902
} system_task_phase_t;

typedef struct {
  system_task_phase_t phase;
  bool run;
  bool alive;
} system_task_fsm_t;

/* Task creation limits checked by system_task_start(). */
#define SYSTEM_TASK_MIN_STACK_BYTES 2048u
#define SYSTEM_TASK_MAX_STACK_BYTES 65536u
#define SYSTEM_TASK_MAX_PRIORITY 24u /* configMAX_PRIORITIES - 1 on ESP-IDF */

/* IDLE, run = alive = false. */
void system_task_fsm_reset(system_task_fsm_t* fsm);

/* SYS_ERR_INVALID_PARAM: fsm NULL. SYS_ERR_INVALID_STATE: not IDLE or a task is still alive. */
sys_status_t system_task_fsm_start(system_task_fsm_t* fsm);

/* Undo a start whose task could not be created. No effect unless RUNNING. */
void system_task_fsm_start_failed(system_task_fsm_t* fsm);

/* Request a stop. *mustWait tells the caller whether to wait for the exit
 * signal. SYS_ERR_INVALID_PARAM if fsm or mustWait is NULL. */
sys_status_t system_task_fsm_stop_begin(system_task_fsm_t* fsm, bool* mustWait);

/* Called by the task when it ends. Returns true if this was the live task
 * reporting its exit, false for a stale/duplicate report (ignored). */
bool system_task_fsm_on_exit(system_task_fsm_t* fsm);

/* Decide the result of a stop after the wait (taken or timed out). */
sys_status_t system_task_fsm_stop_end(system_task_fsm_t* fsm);

/* Validate task creation parameters. name: non-empty; stackBytes within
 * [MIN, MAX]; priority 1..MAX_PRIORITY (0 is the idle priority); core 0 or 1. */
sys_status_t system_task_check_params(const char* name, uint32_t stackBytes, uint32_t priority, int32_t core);

const char* system_task_phase_name(system_task_phase_t phase);

/* Longest single block inside system_task_wait() and system_task_stop()
 * (ISS-005): between slices the waiting task beats its watchdog entry, so a
 * watched task may sleep or wait for longer than its budget. */
#define SYSTEM_TASK_WAIT_SLICE_MS 1000u

/* Next block of a sliced wait: min(remaining, maxSlice); with forever set,
 * remaining is ignored and maxSlice is returned. 0 = the wait is over (or
 * maxSlice is 0). Units are the caller's (ticks on target). */
uint32_t system_task_wait_slice(uint32_t remaining, bool forever, uint32_t maxSlice);

/* Watchdog budget for system_task_set_watch(): 0 (not watched) or within
 * [SYSTEM_WATCH_MIN_BUDGET_MS, SYSTEM_WATCH_MAX_BUDGET_MS] (system_watch.h).
 * SYS_OK or SYS_ERR_INVALID_PARAM. */
sys_status_t system_task_check_watch_budget(uint32_t budgetMs);

#ifdef __cplusplus
}
#endif

#endif
