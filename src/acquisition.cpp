/**
 * @file acquisition.cpp
 * @brief Cyclic Sensor Data Acquisition Engine.
 *
 * Spawns a background task that periodically scans the tag registry, dispatches
 * read commands through the protocol dispatcher, and waits for driver responses
 * to update the shared Tag Runtime data store.
 */
#include "acquisition.h"
#include "logger.h"
#include "tag_registry.h"
#include "tag_runtime.h"
#include "system_task.h"
#include "system_watch.h"

#define MODULE "ACQUISITION"

/* Response queue receive timeout of the task loop. Between two scans the task
 * waits here, so this is how long a stop request can go unnoticed when no
 * response arrives (stop() cannot wake a queue receive). */
#define ACQ_RESPONSE_WAIT_MS 500u

/* protocol_dispatcher_post() blocks up to this long when the dispatcher queue
 * is full (literal 500 ticks in protocol_dispatcher.cpp; 1 tick = 1 ms on this
 * target). */
#define ACQ_DISPATCH_WAIT_MS 500u

/* Bound for acquisition_stop(). The run flag is checked before every tag of a
 * scan and before every response wait, so after a stop request the task blocks
 * for at most one of:
 *  - one protocol_dispatcher_post(): ACQ_DISPATCH_WAIT_MS = 500 ms, or
 *  - one response wait (ACQ_RESPONSE_WAIT_MS = 500 ms) plus handling that one
 *    response (tag_runtime lock, held for microseconds by its users).
 * 500 ms + 4x margin for logging and scheduling on a busy core 1 = 2 s. Not
 * covered: a log line blocked on a full USB-CDC buffer (ISS-024); stop() then
 * returns SYS_ERR_TIMEOUT and can be called again. A tag_runtime lock that
 * is not free (holder hung, TAG_RUNTIME_LOCK_TIMEOUT_MS) still fits. */
#define ACQ_STOP_TIMEOUT_MS 2000u

static_assert(ACQ_STOP_TIMEOUT_MS >= 2 * ACQ_DISPATCH_WAIT_MS,
              "acquisition stop timeout must cover one blocked dispatcher post");
static_assert(ACQ_STOP_TIMEOUT_MS >= 2 * ACQ_RESPONSE_WAIT_MS,
              "acquisition stop timeout must cover one response wait");
static_assert(ACQ_STOP_TIMEOUT_MS >= ACQ_RESPONSE_WAIT_MS + TAG_RUNTIME_LOCK_TIMEOUT_MS,
              "acquisition stop timeout must cover one response wait plus a lock timeout");

/* Log lines in the longest gap below (dispatcher "Queue full" + "Failed to
 * dispatch" for the last tag, then a lock-timeout or read-error line), each
 * counted as a logger mutex wait plus one blocked HWCDC write (its default tx
 * timeout is 100 ms, the same as LOGGER_LOCK_TIMEOUT_MS). */
#define ACQ_LOG_LINES_PER_GAP 3u

/* Longest legitimate gap between two system_task_should_run(&gTask) calls:
 * the last tag of a scan (one dispatcher post) followed by one response wait
 * and one tag_runtime lock timeout, plus the log lines: 2.6 s. Every other
 * gap is shorter (one post per tag, or one wait + lock per loop pass). There
 * is no long sleep: the scan interval is polled through the response wait. */
#define ACQ_LONGEST_GAP_MS (ACQ_DISPATCH_WAIT_MS + ACQ_RESPONSE_WAIT_MS + \
                            TAG_RUNTIME_LOCK_TIMEOUT_MS +                    \
                            ACQ_LOG_LINES_PER_GAP * 2u * LOGGER_LOCK_TIMEOUT_MS)

/* Software watchdog (ISS-005): 10 s, about 4x the longest gap (2.6 s, all
 * bounded waits; normally ~0.5 s). Restarts on a hang in a library call
 * (dispatcher queue, logger) or a loop that stops checking the run flag. */
#define ACQ_WATCH_BUDGET_MS 10000u

static_assert(ACQ_WATCH_BUDGET_MS >= 3u * ACQ_LONGEST_GAP_MS,
              "acquisition watchdog budget must leave a wide margin over the longest gap between beats");
static_assert(ACQ_WATCH_BUDGET_MS > ACQ_STOP_TIMEOUT_MS,
              "a stop that acquisition_stop() still waits for must not trip the watchdog");
static_assert(ACQ_WATCH_BUDGET_MS >= SYSTEM_WATCH_MIN_BUDGET_MS &&
              ACQ_WATCH_BUDGET_MS <= SYSTEM_WATCH_MAX_BUDGET_MS,
              "system_task_set_watch rejects this budget");

static QueueHandle_t gAcqResponseQueue = NULL;
static acquisition_config_t gConfig;
static system_task_t gTask;

static uint32_t gAcqScanInterval = 1000;
static acq_state_t gAcqState = ACQ_STATE_DEINITIALIZED;

// Called by Modbus (or other protocols) to deliver the raw result
sys_status_t acquisition_post_response(const protocol_response_t* response){
  if(response == NULL) return SYS_ERR_INVALID_PARAM;
  // The task's run flag, not gAcqState: gAcqState becomes RUNNING only after the
  // task was created (its first scan may already be answered) and stays RUNNING
  // during a stop, when nobody drains the queue. False before init.
  if(!system_task_should_run(&gTask)) return SYS_ERR_INVALID_STATE;
  if(gAcqResponseQueue == NULL) return SYS_ERR_INVALID_STATE;

  // Push to queue immediately (0 wait time) so the protocol callback is never blocked
  if(xQueueSend(gAcqResponseQueue, response, 0) != pdPASS){
    LOG_WARN(MODULE, "Response queue full!");
    return SYS_ERR_BUSY;
  }
  return SYS_OK;
}

/**
 * @brief Schedules reads for all active registry tags.
 *
 * Sweeps the entire tag table, constructs protocol read requests for tags
 * matching the TAG_ACCESS_READ_ONLY or TAG_ACCESS_READ_WRITE masks, and dispatches
 * them to the dispatcher's queue.
 *
 * @return false if a stop was requested during the pass (the rest is skipped).
 */
static bool acquisition_scan(void){
  for(uint16_t i = 0; i < tag_count(); i++){
    // Each post can block ACQ_DISPATCH_WAIT_MS when the dispatcher queue is
    // full, so a pass can take tag_count() x 500 ms: check before every tag.
    if(!system_task_should_run(&gTask)) return false;

    const tag_config_t* tag = tag_get_at(i);

    if(tag == NULL) continue;
    if(tag->access == TAG_ACCESS_WRITE_ONLY) continue;

    // Build the generic request
    protocol_request_t request;
    request.tag = tag;
    request.operation = OP_READ;

    sys_status_t status = protocol_dispatcher_post(&request);
    if(status != SYS_OK){
      LOG_ERROR(MODULE, "Failed to dispatch read request for tag %s", tag->name);
    }
  }
  return true;
}

// Runs under system_task (ISS-006): tests the task's run flag, never gAcqState,
// which a quick stop->start sets back to RUNNING.
static void acquisition_task(void* pvParameters){
  LOG_INFO(MODULE, "Task started");
  uint32_t lastScanTime = 0;
  protocol_response_t response;

  while(system_task_should_run(&gTask)){
    uint32_t now = millis();
    // Trigger periodic Modbus scan
    if(now - lastScanTime >= gAcqScanInterval){
      if(!acquisition_scan()) break;
      lastScanTime = now;
    }

    // Between scans the task waits for responses here. The wait is short
    // (ACQ_RESPONSE_WAIT_MS) because stop() cannot wake a queue receive.
    if(xQueueReceive(gAcqResponseQueue, &response, pdMS_TO_TICKS(ACQ_RESPONSE_WAIT_MS)) == pdPASS){
      tag_runtime_t* runtime_tag = tag_runtime_get(response.tagId);

      // On a lock timeout (logged by tag_runtime) this response is dropped and
      // nothing is written; the next scan reads the tag again.
      if(runtime_tag != NULL && tag_runtime_lock() == SYS_OK){
        if(response.status == SYS_OK){
          runtime_tag->value = response.value;
          runtime_tag->valid = true;
          runtime_tag->timestamp = millis();
          runtime_tag->changed = true;
        }
        else {
          runtime_tag->valid = false;
        }
        tag_runtime_unlock();

        // Logged after the unlock (no logging under a lock, firmware-conventions §4).
        // config is set once in tag_runtime_init() and never changes.
        if(response.status != SYS_OK){
          LOG_ERROR(MODULE, "Protocol read error for tag %s", runtime_tag->config->name);
        }
      }
    }
  }

  LOG_INFO(MODULE, "Task stopped");
  // Returning ends the task (system_task_exit), which releases acquisition_stop().
}

sys_status_t acquisition_init(const acquisition_config_t* cfg){
  if(gAcqState != ACQ_STATE_DEINITIALIZED){
    LOG_ERROR(MODULE, "Invalid state");
    return SYS_ERR_INVALID_STATE;
  }
  if(cfg == NULL){
    LOG_ERROR(MODULE, "Invalid params");
    return SYS_ERR_INVALID_PARAM;
  }

  LOG_INFO(MODULE, "Initializing...");

  // INVALID_STATE = already initialised by an earlier init attempt that failed later on.
  sys_status_t st = system_task_init(&gTask);
  if(st != SYS_OK && st != SYS_ERR_INVALID_STATE){
    LOG_ERROR(MODULE, "Task init failed (%d)", (int)st);
    return st;
  }
  st = system_task_set_watch(&gTask, ACQ_WATCH_BUDGET_MS);
  if(st != SYS_OK){
    LOG_WARN(MODULE, "Watchdog not set (%d): runs unwatched", (int)st);
  }

  memcpy(&gConfig, cfg, sizeof(acquisition_config_t));
  gAcqScanInterval = gConfig.scanIntervalMs;

  if(gAcqResponseQueue == NULL) gAcqResponseQueue = xQueueCreate(30, sizeof(protocol_response_t));
  if(gAcqResponseQueue == NULL){
    LOG_ERROR(MODULE, "Failed to create response queue");
    return SYS_ERR_NO_MEMORY;
  }

  gAcqState = ACQ_STATE_INITIALIZED;
  LOG_INFO(MODULE, "Initialize success (%lu ms)", gAcqScanInterval);
  return SYS_OK;
}

sys_status_t acquisition_start(void){
  if(gAcqState != ACQ_STATE_INITIALIZED && gAcqState != ACQ_STATE_STOPPED){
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
  // Drop responses left from before the last stop: the new task would store them
  // as valid with a fresh timestamp, possibly long after they were read.
  // No producer posts now (acquisition_post_response refuses while the run flag is false).
  xQueueReset(gAcqResponseQueue);

  // Refused (INVALID_STATE) while a previous task is still alive or stopping.
  sys_status_t st = system_task_start(&gTask, acquisition_task, "Acquisition", 4096, 5, 1, NULL);
  if(st != SYS_OK){
    LOG_ERROR(MODULE, "Failed to start task (%d)", (int)st);
    return st;
  }

  gAcqState = ACQ_STATE_RUNNING;
  return SYS_OK;
}

sys_status_t acquisition_stop(void){
  if(gAcqState == ACQ_STATE_INITIALIZED || gAcqState == ACQ_STATE_STOPPED){
    return SYS_OK;  // nothing running: stop is idempotent
  }
  if(gAcqState != ACQ_STATE_RUNNING){
    LOG_ERROR(MODULE, "Invalid State");
    return SYS_ERR_INVALID_STATE;
  }

  LOG_INFO(MODULE, "Stopping...");
  sys_status_t st = system_task_stop(&gTask, ACQ_STOP_TIMEOUT_MS);
  if(st != SYS_OK){
    // State stays RUNNING (task still stopping, start refused): call stop() again.
    LOG_ERROR(MODULE, "Stop failed (%d), retry stop", (int)st);
    return st;
  }

  gAcqState = ACQ_STATE_STOPPED;
  LOG_INFO(MODULE, "Stopped");
  return SYS_OK;
}

acq_state_t acquisition_get_state(void){
  return gAcqState;
}
