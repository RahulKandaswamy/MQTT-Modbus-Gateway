#ifndef SYSTEM_TASK_H
#define SYSTEM_TASK_H

/**
 * @file system_task.h
 * @brief Bounded start/stop for a service task (ISS-006, firmware-conventions §2).
 *
 * One system_task_t per service, as a static in the service's .cpp:
 *
 *   static system_task_t gTask;
 *   init:   system_task_init(&gTask);                 once, before anything else
 *   start:  system_task_start(&gTask, fn, "name", 4096, 5, 1, NULL);
 *   stop:   system_task_stop(&gTask, 2000);           returns when the task has exited
 *
 *   static void fn(void*) {
 *     while (system_task_should_run(&gTask)) {
 *       ... block on a queue with a SHORT timeout (<= 1000 ms), or
 *       if (!system_task_wait(&gTask, pdMS_TO_TICKS(intervalMs))) break;   // long sleep
 *     }
 *     ... cleanup owned by the task ...
 *   }                                                 // returning ends the task
 *
 * The task runs inside a helper entry function: it records its own handle,
 * calls fn(arg), and calls system_task_exit() when fn returns. A service can
 * therefore simply return (also early, on an error). system_task_exit() may
 * still be called from deep inside the task; it does not return.
 *
 * Rules:
 *  - start() is refused (SYS_ERR_INVALID_STATE) unless the phase is IDLE, i.e. the
 *    previous task was seen to exit. After a stop() timeout the phase stays STOPPING
 *    and start() keeps refusing; call stop() again to wait again.
 *  - stop() on IDLE returns SYS_OK (idempotent). stop() clears the run flag, wakes a
 *    task blocked in system_task_wait() and waits up to timeoutMs for
 *    system_task_exit(). It cannot wake a task blocked on the service's own queue:
 *    keep those timeouts short, or post a message to the queue before calling stop().
 *  - start()/stop() are for one controller task at a time (the supervisor). Never
 *    call them from the task itself (stop returns SYS_ERR_INVALID_STATE) or from an
 *    ISR / event callback (stop blocks).
 *  - The helper never deletes another task. The task ends itself in system_task_exit().
 *  - The wake-up uses a semaphore owned by this object, not a task notification, so
 *    stop() never touches the handle of a task that may be deleting itself, and the
 *    task's notification slot stays free for the service.
 *  - All storage is static (no heap besides the task's own stack/TCB).
 *
 * Watchdog (ISS-005, system_monitor.h):
 *  - system_task_set_watch(&gTask, budgetMs) once in mod_init (before start)
 *    makes every task of this object watched: the entry function registers
 *    the task (name = task name, owner = the task) before fn runs, and
 *    system_task_exit() removes it before the task is deleted. If the
 *    registry is full the task runs unwatched (WARN logged once per object).
 *  - Budget: 0 or SYSTEM_WATCH_MIN_BUDGET_MS (3 s) .. SYSTEM_WATCH_MAX_BUDGET_MS.
 *  - The task proves progress ("beats") whenever it calls
 *    system_task_should_run(&itsOwnObject) (also inside system_task_wait()),
 *    or system_task_beat(&itsOwnObject). Calls on another object, or from a
 *    task that is not the object's live task, beat nothing. A loop that checks the run flag every iteration and
 *    per unit of work (per tag, per topic) needs nothing else. Budget = longest
 *    time between two such calls (one blocking library call, a cleanup) plus
 *    margin; overrunning it restarts the device as a crash.
 *  - system_task_wait() blocks at most SYSTEM_TASK_WAIT_SLICE_MS at a time and
 *    beats in between: a watched task may sleep longer than its budget.
 *  - system_task_stop() waits in slices too and beats the CALLER's own entry
 *    (the supervisor's) in between: a bounded stop wait never trips the
 *    caller's watchdog; the stopped task is judged by its own entry.
 *  - should_run()/beat() beat only when the caller IS t's task, so library
 *    tasks (callbacks deciding whether to queue) and other services asking
 *    whether this one accepts work (mqtt_accepting()) neither keep a hung
 *    service alive nor beat their own entry by asking.
 */

#include <stdbool.h>
#include <stdint.h>

#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#include "system_err.h"
#include "system_task_fsm.h"

/* stop() clamps its timeout to this (so pdMS_TO_TICKS cannot overflow). */
#define SYSTEM_TASK_MAX_STOP_TIMEOUT_MS 60000u

typedef struct {
  system_task_fsm_t fsm;          /* guarded by lock */
  TaskHandle_t handle;            /* guarded by lock; set by the task itself, NULL when no task */
  TaskFunction_t fn;              /* guarded by lock; service function from start() */
  void* arg;                      /* guarded by lock; its argument */
  const char* name;               /* from start(); must point at static storage */
  SemaphoreHandle_t exited;       /* given by the task in exit() */
  SemaphoreHandle_t wake;         /* given by stop() to cut system_task_wait() short */
  StaticSemaphore_t exitedBuf;
  StaticSemaphore_t wakeBuf;
  portMUX_TYPE lock;
  uint32_t watchBudgetMs;         /* guarded by lock; 0 = not watched */
  bool watchFailLogged;           /* written only by the object's (single) live task */
  bool initialized;
} system_task_t;

/* Once per object, before any other call. SYS_ERR_INVALID_PARAM if t is NULL,
 * SYS_ERR_INVALID_STATE if already initialised. */
sys_status_t system_task_init(system_task_t* t);

/* Create the task pinned to core. stackBytes as for xTaskCreatePinnedToCore
 * (bytes on ESP-IDF). name must be static (string literal).
 * SYS_ERR_INVALID_PARAM: bad argument (see system_task_check_params).
 * SYS_ERR_INVALID_STATE: not initialised, or phase is not IDLE.
 * SYS_ERR_NO_MEMORY: task creation failed (phase back to IDLE). */
sys_status_t system_task_start(system_task_t* t, TaskFunction_t fn, const char* name,
                               uint32_t stackBytes, UBaseType_t priority, BaseType_t core,
                               void* arg);

/* Stop and wait up to timeoutMs (clamped to SYSTEM_TASK_MAX_STOP_TIMEOUT_MS)
 * for the task to exit. Waits in slices of SYSTEM_TASK_WAIT_SLICE_MS and
 * beats the caller's own watchdog entry between them.
 * SYS_OK: task gone (or there was none), phase IDLE.
 * SYS_ERR_TIMEOUT: task still alive, phase STOPPING; call again later.
 * SYS_ERR_INVALID_STATE: not initialised, or called from the task itself. */
sys_status_t system_task_stop(system_task_t* t, uint32_t timeoutMs);

/* Watchdog budget for the tasks of this object (see "Watchdog" above).
 * 0 = not watched (default). Takes effect at the next start(); call it in
 * mod_init. SYS_ERR_INVALID_PARAM: t NULL, or budgetMs not 0 and outside
 * [SYSTEM_WATCH_MIN_BUDGET_MS, SYSTEM_WATCH_MAX_BUDGET_MS] (system_task_check_watch_budget).
 * SYS_ERR_INVALID_STATE: not initialised. */
sys_status_t system_task_set_watch(system_task_t* t, uint32_t budgetMs);

/* Task side: loop condition. false once stop() was requested. When called by
 * t's own task, also beats its watchdog entry; any other caller only reads. */
bool system_task_should_run(system_task_t* t);

/* Task side: interruptible sleep. Returns early when stop() is requested.
 * Blocks at most SYSTEM_TASK_WAIT_SLICE_MS at a time and beats between slices;
 * portMAX_DELAY waits until stop(). Returns system_task_should_run() after waking. */
bool system_task_wait(system_task_t* t, TickType_t ticks);

/* Task side: beat the watchdog entry of t's task, for long work that does not
 * check system_task_should_run() in between. No-op unless the caller is t's
 * live task, if unwatched, or if t is NULL / not initialised. */
void system_task_beat(system_task_t* t);

/* Task side: end the task from anywhere inside it (returning from fn does the
 * same). Clears the handle, signals stop(), deletes the calling task. Does not
 * return. Called by a task that is not t's live task, it only deletes the
 * caller and leaves t untouched. */
void system_task_exit(system_task_t* t);

system_task_phase_t system_task_phase(system_task_t* t);

/* true from start() until the task has called system_task_exit(). */
bool system_task_is_alive(system_task_t* t);

/* Handle of the live task, or NULL. For diagnostics (stack high-water mark);
 * do not notify or delete it. */
TaskHandle_t system_task_handle(system_task_t* t);

#endif
