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
 * for the task to exit.
 * SYS_OK: task gone (or there was none), phase IDLE.
 * SYS_ERR_TIMEOUT: task still alive, phase STOPPING; call again later.
 * SYS_ERR_INVALID_STATE: not initialised, or called from the task itself. */
sys_status_t system_task_stop(system_task_t* t, uint32_t timeoutMs);

/* Task side: loop condition. false once stop() was requested. */
bool system_task_should_run(system_task_t* t);

/* Task side: interruptible sleep. Returns early when stop() is requested.
 * Returns system_task_should_run() after waking. */
bool system_task_wait(system_task_t* t, TickType_t ticks);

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
