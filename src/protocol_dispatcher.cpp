#include "protocol_dispatcher.h"
#include "modbus_service.h"
#include "logger.h"
#include "system_service.h"
#include "system_task.h"
#include "system_watch.h"

#define MODULE "PROTOCOL-DISPATCHER"

/* Request queue receive timeout of the task loop: how long a stop request can
 * go unnoticed while no request arrives (stop() cannot wake a queue receive). */
#define DISPATCHER_RX_TIMEOUT_MS 1000u

/* Log lines one dispatch can write at most (a failed Modbus write: "Dispatching
 * MODBUS write", the modbus_service lock-timeout or write-error line, "Modbus
 * write failed"; a system read: the system_service line, a full acquisition
 * queue, "System read failed"), each counted as a logger mutex wait plus one
 * blocked HWCDC write (default tx timeout 100 ms = LOGGER_LOCK_TIMEOUT_MS). */
#define DISPATCHER_LOG_LINES_PER_REQUEST 3u

/* Longest single dispatch: a Modbus request whose modbus_lock() times out
 * (MODBUS_LOCK_TIMEOUT_MS; eModbus addRequest() itself only queues, us) plus
 * the log lines. A system read does not block (acquisition_post_response()
 * sends with 0 wait). */
#define DISPATCHER_LONGEST_DISPATCH_MS (MODBUS_LOCK_TIMEOUT_MS + \
                                        DISPATCHER_LOG_LINES_PER_REQUEST * 2u * LOGGER_LOCK_TIMEOUT_MS)

/* Longest legitimate gap between two system_task_should_run(&gTask) calls:
 * one receive that waits almost its full timeout, then one dispatch: 2.6 s. */
#define DISPATCHER_LONGEST_GAP_MS (DISPATCHER_RX_TIMEOUT_MS + DISPATCHER_LONGEST_DISPATCH_MS)

/* Bound for protocol_dispatcher_stop(): the task notices a stop within one
 * gap (2.6 s); 4 s leaves 1.4 s for scheduling on a busy core 1. Not covered:
 * a log line blocked longer on USB-CDC (ISS-024); stop() then returns
 * SYS_ERR_TIMEOUT and can be called again. */
#define DISPATCHER_STOP_TIMEOUT_MS 4000u

/* Software watchdog (ISS-005): 10 s, about 4x the longest gap (2.6 s, all
 * bounded waits; normally one receive timeout or microseconds per request).
 * Restarts on a hang in eModbus addRequest(), the logger, or a loop that stops
 * checking the run flag. */
#define DISPATCHER_WATCH_BUDGET_MS 10000u

static_assert(DISPATCHER_RX_TIMEOUT_MS <= 1000u,
              "service queue waits must stay short (firmware-conventions §2)");
static_assert(DISPATCHER_STOP_TIMEOUT_MS > DISPATCHER_LONGEST_GAP_MS,
              "dispatcher stop timeout must cover one receive wait plus one dispatch");
static_assert(DISPATCHER_STOP_TIMEOUT_MS <= SYSTEM_TASK_MAX_STOP_TIMEOUT_MS,
              "system_task_stop clamps longer timeouts");
static_assert(DISPATCHER_WATCH_BUDGET_MS >= 3u * DISPATCHER_LONGEST_GAP_MS,
              "dispatcher watchdog budget must leave a wide margin over the longest gap between beats");
static_assert(DISPATCHER_WATCH_BUDGET_MS > DISPATCHER_STOP_TIMEOUT_MS,
              "a stop that protocol_dispatcher_stop() still waits for must not trip the watchdog");
static_assert(DISPATCHER_WATCH_BUDGET_MS >= SYSTEM_WATCH_MIN_BUDGET_MS &&
              DISPATCHER_WATCH_BUDGET_MS <= SYSTEM_WATCH_MAX_BUDGET_MS,
              "system_task_set_watch rejects this budget");

static QueueHandle_t gQueue = NULL;
static system_task_t gTask;
static protocol_dispatcher_state_t gState = PROTOCOL_DISPATCHER_STATE_DEINITIALIZED;

protocol_dispatcher_state_t protocol_dispatcher_get_state(){
  return gState;
}

sys_status_t protocol_dispatcher_post(const protocol_request_t *request){
  // The task's run flag, not gState: gState becomes RUNNING only after the task
  // was created and stays RUNNING during a stop, when nobody drains the queue.
  // False before init (gTask not initialised).
  if(!system_task_should_run(&gTask) || gQueue == NULL){
    LOG_ERROR(MODULE, "Invalid state");
    return SYS_ERR_INVALID_STATE;
  }

  if(request == NULL || request->tag == NULL){
    LOG_ERROR(MODULE, "Invalid parameter");
    return SYS_ERR_INVALID_PARAM;
  }

  if(xQueueSend(gQueue, request, pdMS_TO_TICKS(PROTOCOL_DISPATCHER_POST_WAIT_MS)) != pdPASS){
    LOG_WARN(MODULE, "Queue full");
    return SYS_ERR_BUSY;
  }

  return SYS_OK;
}

/* One request. Every failure path logs its own line (with the tag name where
 * known), so the caller does not log again. A failed Modbus read is logged
 * by modbus_read_request() only; a failed write (once per command) also here. Bounded: see
 * DISPATCHER_LONGEST_DISPATCH_MS. */
static sys_status_t dispatch_request(const protocol_request_t *request){
  if(request == NULL || request->tag == NULL){
    LOG_ERROR(MODULE, "Invalid params");
    return SYS_ERR_INVALID_PARAM;
  }

  switch(request->tag->source){
    case TAG_SOURCE_MODBUS:
      if(request->operation == OP_READ){
        // No line here: every failure path of modbus_read_request() logs its
        // own, rate-limited where it repeats every scan (refused reads, lock
        // timeouts). A second unthrottled line per tag per scan would undo that.
        if(modbus_read_request(request) != SYS_OK){
          return SYS_ERR_FAIL;
        }
      }
      else if (request->operation == OP_WRITE) {
        LOG_INFO(MODULE, "Dispatching MODBUS write : %s", request->tag->name);
        if(modbus_write_request(request) != SYS_OK){
          LOG_ERROR(MODULE, "Modbus write failed for %s", request->tag->name);
          return SYS_ERR_FAIL;
        }
      }
      break;

    case TAG_SOURCE_SYSTEM:
      if (request->operation == OP_READ) {
        if (system_service_read_request(request) != SYS_OK) {
          LOG_ERROR(MODULE, "System read failed for %s", request->tag->name);
          return SYS_ERR_FAIL;
        }
      }
      break;

    case TAG_SOURCE_CAN:
      LOG_INFO(MODULE, "Dispatching CAN request : %s", request->tag->name);
      break;

    default:
      LOG_ERROR(MODULE, "Unsupported source");
      return SYS_ERR_FAIL;
  }

  return SYS_OK;
}

// Runs under system_task (ISS-006): tests the task's run flag, never gState,
// which a quick stop->start sets back to RUNNING. Each should_run() call beats
// the watchdog (DISPATCHER_WATCH_BUDGET_MS).
static void protocolDispatcherTask(void *pv){
  (void)pv;
  protocol_request_t request;
  LOG_INFO(MODULE, "Task started");

  while(system_task_should_run(&gTask)){
    // Short wait: stop() cannot wake a queue receive (DISPATCHER_STOP_TIMEOUT_MS).
    if(xQueueReceive(gQueue, &request, pdMS_TO_TICKS(DISPATCHER_RX_TIMEOUT_MS)) != pdPASS){
      continue;  // nothing to do; check the run flag again
    }

    // Failures are logged inside dispatch_request(); the request is dropped
    // (acquisition reads the tag again next scan).
    (void)dispatch_request(&request);
  }

  // Requests still queued stay there until the next start() drops them.
  LOG_INFO(MODULE, "Task stopped");
  // Returning ends the task (system_task_exit), which releases protocol_dispatcher_stop().
}

sys_status_t protocol_dispatcher_init(){
  if(gState != PROTOCOL_DISPATCHER_STATE_DEINITIALIZED){
    LOG_ERROR(MODULE, "Invalid state");
    return SYS_ERR_INVALID_STATE;
  }

  LOG_INFO(MODULE, "Initializing...");

  // INVALID_STATE = already initialised by an earlier init attempt that failed later on.
  sys_status_t st = system_task_init(&gTask);
  if(st != SYS_OK && st != SYS_ERR_INVALID_STATE){
    LOG_ERROR(MODULE, "Task init failed (%d)", (int)st);
    return st;
  }
  st = system_task_set_watch(&gTask, DISPATCHER_WATCH_BUDGET_MS);
  if(st != SYS_OK){
    LOG_WARN(MODULE, "Watchdog not set (%d): runs unwatched", (int)st);
  }

  if(gQueue == NULL) gQueue = xQueueCreate(30, sizeof(protocol_request_t));
  if(gQueue == NULL){
    LOG_ERROR(MODULE, "Queue creation failed");
    return SYS_ERR_NO_MEMORY;
  }

  gState = PROTOCOL_DISPATCHER_STATE_INITIALIZED;
  LOG_INFO(MODULE, "Initialize success");
  return SYS_OK;
}

sys_status_t protocol_dispatcher_start(){
  if(gState != PROTOCOL_DISPATCHER_STATE_INITIALIZED && gState != PROTOCOL_DISPATCHER_STATE_STOPPED){
    LOG_ERROR(MODULE, "Invalid state");
    return SYS_ERR_INVALID_STATE;
  }

  // Only with no task alive (phase IDLE) may the queue be reset; start/stop have
  // one caller at a time, so the phase cannot change before system_task_start().
  if(system_task_phase(&gTask) != SYSTEM_TASK_PHASE_IDLE){
    LOG_WARN(MODULE, "Previous task still stopping, start refused");
    return SYS_ERR_INVALID_STATE;
  }

  LOG_INFO(MODULE, "Starting...");
  // Drop requests queued before the last stop: a write command must not reach
  // an actuator long after it was sent, and stale reads are repeated by the
  // next scan anyway. No new producer gets in now (protocol_dispatcher_post
  // refuses while the run flag is false).
  xQueueReset(gQueue);

  sys_status_t st = system_task_start(&gTask, protocolDispatcherTask, "protocol_dispatcher", 4096, 5, 1, NULL);
  if(st != SYS_OK){
    LOG_ERROR(MODULE, "Failed to start task (%d)", (int)st);
    return st;
  }

  gState = PROTOCOL_DISPATCHER_STATE_RUNNING;
  return SYS_OK;
}

sys_status_t protocol_dispatcher_stop(){
  if(gState == PROTOCOL_DISPATCHER_STATE_INITIALIZED || gState == PROTOCOL_DISPATCHER_STATE_STOPPED){
    return SYS_OK;  // nothing running: stop is idempotent
  }
  if(gState != PROTOCOL_DISPATCHER_STATE_RUNNING){
    LOG_ERROR(MODULE, "Invalid state");
    return SYS_ERR_INVALID_STATE;
  }

  LOG_INFO(MODULE, "Stopping...");
  // Bounded wait for the task to return; never vTaskDelete (it may hold the
  // Modbus mutex or the logger mutex).
  sys_status_t st = system_task_stop(&gTask, DISPATCHER_STOP_TIMEOUT_MS);
  if(st != SYS_OK){
    // State stays RUNNING (task still stopping, start refused): call stop() again.
    LOG_ERROR(MODULE, "Stop failed (%d), retry stop", (int)st);
    return st;
  }

  gState = PROTOCOL_DISPATCHER_STATE_STOPPED;
  LOG_INFO(MODULE, "Stopped");
  return SYS_OK;
}
