/**
 * @file acquisition.cpp
 * @brief Cyclic Sensor Data Acquisition Engine.
 *
 * Spawns a background task that periodically scans the tag registry, dispatches
 * read commands through the protocol dispatcher, and waits for driver responses
 * to update the shared Tag Runtime data store.
 */
#include "acquisition.h"
#include "acquisition_age.h"
#include "logger.h"
#include "protocol_dispatcher.h"
#include "tag_registry.h"
#include "tag_runtime.h"
#include "tag_runtime_limit.h"
#include "system_task.h"
#include "system_watch.h"

#define MODULE "ACQUISITION"

/* Response queue receive timeout of the task loop. Between two scans the task
 * waits here, so this is how long a stop request can go unnoticed when no
 * response arrives (stop() cannot wake a queue receive). */
#define ACQ_RESPONSE_WAIT_MS 500u

/* protocol_dispatcher_post() blocks up to this long when the dispatcher queue
 * is full. Taken from the dispatcher, so raising its wait grows the gap, stop
 * and watchdog math below (and the static_asserts fail if they no longer fit). */
#define ACQ_DISPATCH_WAIT_MS PROTOCOL_DISPATCHER_POST_WAIT_MS

/* Hot-path log lines (reply dropped on a full queue, read request not sent,
 * read failed, values gone stale) are written at most once per this interval, with the
 * number left out since the previous line (ISS-043, ISS-046). */
#define ACQ_LOG_INTERVAL_MS 10000u

/* Log lines in the longest gap below (a tag whose read request is not sent:
 * the dispatcher's "Queue full" / "Invalid state", a tag_runtime lock-timeout
 * line, the rate-limited "not sent" line), each counted as a logger mutex
 * wait plus one blocked HWCDC write (its default tx timeout is 100 ms, the
 * same as LOGGER_LOCK_TIMEOUT_MS). */
#define ACQ_LOG_LINES_PER_GAP 3u
#define ACQ_LOG_LINE_MS (2u * LOGGER_LOCK_TIMEOUT_MS)

/* Longest legitimate gap between two system_task_should_run(&gTask) calls:
 * one tag of a scan whose request is not sent (a dispatcher post that waits
 * its full time, then the tag_runtime lock that marks the tag invalid, bounded
 * to TAG_RUNTIME_LOCK_TIMEOUT_MS), plus the log lines: 2.1 s. The other gaps
 * are shorter (static_asserts below): the stale check at the top of a loop
 * pass (one lock + one line) and the response wait (one wait + one lock + one
 * line). The run flag is checked after the stale check, before every tag,
 * after the scan and before every response wait, so these never add up.
 * There is no long sleep: the scan interval is polled through the response
 * wait. */
#define ACQ_LONGEST_GAP_MS (ACQ_DISPATCH_WAIT_MS + TAG_RUNTIME_LOCK_TIMEOUT_MS + \
                            ACQ_LOG_LINES_PER_GAP * ACQ_LOG_LINE_MS)
#define ACQ_STALE_CHECK_GAP_MS (TAG_RUNTIME_LOCK_TIMEOUT_MS + ACQ_LOG_LINE_MS)
#define ACQ_RESPONSE_GAP_MS (ACQ_RESPONSE_WAIT_MS + TAG_RUNTIME_LOCK_TIMEOUT_MS + ACQ_LOG_LINE_MS)

static_assert(ACQ_LONGEST_GAP_MS >= ACQ_STALE_CHECK_GAP_MS,
              "the stale check gap must stay within the longest gap");
static_assert(ACQ_LONGEST_GAP_MS >= ACQ_RESPONSE_GAP_MS,
              "the response wait gap must stay within the longest gap");

/* Bound for acquisition_stop(). A stop request is seen within one gap
 * (ACQ_LONGEST_GAP_MS, 2.1 s). Then the task logs "Task stopped" (one more
 * log line) and exits; the remaining 1 s covers scheduling on a busy core 1:
 * 2.1 + 0.2 + 1 = 3.3 s. Not covered: a log line blocked on a full USB-CDC
 * buffer for longer than the HWCDC tx timeout (ISS-024); stop() then returns
 * SYS_ERR_TIMEOUT and can be called again. */
#define ACQ_STOP_TIMEOUT_MS (ACQ_LONGEST_GAP_MS + ACQ_LOG_LINE_MS + 1000u)

static_assert(ACQ_STOP_TIMEOUT_MS > ACQ_LONGEST_GAP_MS,
              "acquisition stop timeout must cover the longest gap between run flag checks");
static_assert(ACQ_STOP_TIMEOUT_MS <= SYSTEM_TASK_MAX_STOP_TIMEOUT_MS,
              "system_task_stop clamps longer timeouts");

/* Software watchdog (ISS-005): 10 s, almost 5x the longest gap (2.1 s, all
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

/* Age after which a valid value with no new good read becomes invalid
 * (ISS-043); set in acquisition_init(), read by the task only. */
static uint32_t gMaxAgeMs = ACQUISITION_MAX_AGE_MIN_MS;

/* Rate limit of "Response queue full": producers are the eModbus worker and
 * the dispatcher task (system reads), so it is written under a spinlock. */
static tag_runtime_limit_t gQueueFullLogLimit;
static portMUX_TYPE gQueueFullLogMux = portMUX_INITIALIZER_UNLOCKED;

/* Rate limits used by the acquisition task only (no lock needed). */
static tag_runtime_limit_t gNotSentLogLimit;
static tag_runtime_limit_t gStaleLogLimit;
static tag_runtime_limit_t gReadFailLogLimit;
static uint32_t gStaleNotNamed;  // tags gone stale and not named in a log line (saturating)

/* Oldest valid value (acquisition_age.h), acquisition task only: the full
 * stale check runs only on passes where some value can be stale. */
static acquisition_expiry_t gExpiry;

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
    // The reply is lost and the tag keeps its last value; if its replies keep
    // being lost, the stale check invalidates it after the max age (ISS-043).
    // Runs on the caller's task (eModbus worker): rate-limited.
    uint32_t now = millis();
    uint32_t suppressed = 0;
    portENTER_CRITICAL(&gQueueFullLogMux);
    bool report = tag_runtime_limit_take(&gQueueFullLogLimit, now, ACQ_LOG_INTERVAL_MS, &suppressed);
    portEXIT_CRITICAL(&gQueueFullLogMux);
    if(report){
      LOG_WARN(MODULE, "Response queue full, reply for tag id %lu dropped (%lu more since last report)",
               (unsigned long)response->tagId, (unsigned long)suppressed);
    }
    return SYS_ERR_BUSY;
  }
  return SYS_OK;
}

/* Adds n to a saturating counter. */
static uint32_t add_saturating(uint32_t a, uint32_t n){
  return (a > UINT32_MAX - n) ? UINT32_MAX : a + n;
}

/**
 * @brief Marks valid tags with no good read for longer than gMaxAgeMs invalid
 * (ISS-043): a tag whose request was never sent, whose reply was dropped, or
 * whose reply never came (hung eModbus worker) is no longer published.
 *
 * Runs on every loop pass where gExpiry says a value can be stale (and once
 * when the task starts), so a value is invalid at most one pass (~0.5 s, or
 * one scan's dispatch time) after its max age. Bounded: one tag_runtime lock
 * (on a timeout, logged by tag_runtime, gExpiry is left as it is and the next
 * pass tries again), microseconds per tag under it, then at most one log line,
 * rate-limited, for tags that went stale (a tag that stays invalid is not
 * logged again). The timestamp is kept: it stays the time of the last good read.
 *
 * @return false if the runtime lock was not taken (nothing checked).
 */
static bool acquisition_expire_stale(uint32_t now){
  uint16_t count = tag_count();
  if(count == 0){                            // no runtime storage: nothing to check
    acquisition_expiry_clear(&gExpiry);
    return true;
  }
  if(tag_runtime_lock() != SYS_OK) return false;

  // Rebuilt from the values still valid after this check (task-only state).
  acquisition_expiry_clear(&gExpiry);
  uint32_t expired = 0;
  const char* firstName = NULL;
  uint32_t firstAgeMs = 0;
  for(uint16_t i = 0; i < count; i++){
    // Cannot log here: i < tag_count() and the runtime is initialised (locked).
    tag_runtime_t* rt = tag_runtime_get_at(i);
    if(rt == NULL || !rt->valid) continue;
    // `now` was read before the lock, after every timestamp this task wrote.
    if(!acquisition_value_stale(now, rt->timestamp, gMaxAgeMs)){
      acquisition_expiry_note(&gExpiry, rt->timestamp, now);
      continue;
    }
    rt->valid = false;
    if(expired == 0){
      // config and its name are set at init and never change.
      firstName = (rt->config != NULL && rt->config->name != NULL) ? rt->config->name : "?";
      firstAgeMs = now - rt->timestamp;
    }
    expired++;
  }
  // Cannot fail: tag_runtime_lock() just returned SYS_OK in this task.
  (void)tag_runtime_unlock();

  if(expired == 0) return true;
  gStaleNotNamed = add_saturating(gStaleNotNamed, expired);
  if(tag_runtime_limit_take(&gStaleLogLimit, now, ACQ_LOG_INTERVAL_MS, NULL)){
    LOG_ERROR(MODULE, "Tag %s: no reply for %lu s, value invalid (%lu more tags since last report)",
              firstName, (unsigned long)(firstAgeMs / 1000u), (unsigned long)(gStaleNotNamed - 1u));
    gStaleNotNamed = 0;
  }
  return true;
}

/**
 * @brief A read request for the tag at registry index `index` could not be
 * sent (dispatcher stopped, queue full): marks the tag invalid at once (ISS-043)
 * instead of waiting for the age limit, and logs it, rate-limited.
 * Bounded: one tag_runtime lock (on a timeout, logged by tag_runtime, the tag is
 * left as it is; the stale check still catches it) and one log line.
 */
static void acquisition_read_not_sent(uint16_t index, const tag_config_t* tag, sys_status_t status){
  bool invalidated = false;
  if(tag_runtime_lock() == SYS_OK){
    // Runtime index i was built from tag_get_at(i); check it is the same tag.
    tag_runtime_t* rt = tag_runtime_get_at(index);
    if(rt != NULL && rt->config == tag){
      rt->valid = false;
      invalidated = true;
    }
    // Cannot fail: tag_runtime_lock() just returned SYS_OK in this task.
    (void)tag_runtime_unlock();
  }

  uint32_t suppressed = 0;
  if(tag_runtime_limit_take(&gNotSentLogLimit, millis(), ACQ_LOG_INTERVAL_MS, &suppressed)){
    LOG_ERROR(MODULE, "Read request for tag %s not sent (%d)%s (%lu more since last report)",
              tag->name, (int)status, invalidated ? ", value invalid" : "",
              (unsigned long)suppressed);
  }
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
      acquisition_read_not_sent(i, tag, status);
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
  // gExpiry may not cover values left valid before this task started (a
  // previous run): check every tag once before trusting it.
  bool checkAll = true;

  while(system_task_should_run(&gTask)){
    uint32_t now = millis();
    // Values past their max age become invalid on every pass, not only at scan
    // start (ADR 0014: never valid longer than the max age, give or take one
    // pass). Usually skipped without the lock: no tracked value is old enough.
    if(checkAll || acquisition_expiry_due(&gExpiry, now, gMaxAgeMs)){
      if(acquisition_expire_stale(now)) checkAll = false;
      // Ends the stale check gap (ACQ_STALE_CHECK_GAP_MS) before the scan or
      // the response wait starts a new one; also beats the watchdog.
      if(!system_task_should_run(&gTask)) break;
    }

    // Trigger periodic Modbus scan
    if(now - lastScanTime >= gAcqScanInterval){
      if(!acquisition_scan()) break;
      lastScanTime = now;
      // Ends the gap of the last tag before the response wait starts a new
      // one (keeps ACQ_LONGEST_GAP_MS a single step; also beats the watchdog).
      if(!system_task_should_run(&gTask)) break;
    }

    // Between scans the task waits for responses here. The wait is short
    // (ACQ_RESPONSE_WAIT_MS) because stop() cannot wake a queue receive.
    if(xQueueReceive(gAcqResponseQueue, &response, pdMS_TO_TICKS(ACQ_RESPONSE_WAIT_MS)) == pdPASS){
      tag_runtime_t* runtime_tag = tag_runtime_get(response.tagId);

      // On a lock timeout (logged by tag_runtime) this response is dropped and
      // nothing is written; the next scan reads the tag again.
      if(runtime_tag != NULL && tag_runtime_lock() == SYS_OK){
        bool wasValid = runtime_tag->valid;
        uint32_t readMs = millis();
        if(response.status == SYS_OK){
          runtime_tag->value = response.value;
          runtime_tag->valid = true;
          runtime_tag->timestamp = readMs;
          runtime_tag->changed = true;
        }
        else {
          runtime_tag->valid = false;
        }
        // Cannot fail: tag_runtime_lock() just returned SYS_OK in this task
        // (initialised, and this task holds the mutex).
        (void)tag_runtime_unlock();

        // Task-only state: arms the stale check if no value was tracked (a
        // newer read never replaces the tracked oldest one).
        if(response.status == SYS_OK) acquisition_expiry_note(&gExpiry, readMs, readMs);

        // Logged after the unlock (no logging under a lock, firmware-conventions §4).
        // config is set once in tag_runtime_init() and never changes.
        // Failure responses come every scan for a refused tag or a dead slave
        // (ISS-043): only a valid -> invalid change is logged, rate-limited. The
        // cause is logged by the protocol service: refused reads, rejected
        // replies, lock timeouts and a full eModbus queue rate-limited; Modbus
        // timeouts and exceptions (on_modbus_error) still once per failure, not
        // rate-limited (ISS-046).
        if(response.status != SYS_OK && wasValid){
          uint32_t suppressed = 0;
          if(tag_runtime_limit_take(&gReadFailLogLimit, millis(), ACQ_LOG_INTERVAL_MS, &suppressed)){
            LOG_ERROR(MODULE, "Tag %s: read failed (%d), value invalid (%lu more since last report)",
                      runtime_tag->config->name, (int)response.status, (unsigned long)suppressed);
          }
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

  uint32_t modbusTimeoutMs = gConfig.modbusTimeoutMs;
  if(modbusTimeoutMs == 0){
    modbusTimeoutMs = ACQ_DEFAULT_MODBUS_TIMEOUT_MS;
    LOG_WARN(MODULE, "Modbus timeout not given, value age limit assumes %lu ms",
             (unsigned long)modbusTimeoutMs);
  }
  // Only Modbus reads share the bus and can wait behind each other's timeouts.
  // The registry is loaded before this step and does not change until reboot.
  uint16_t busReadTags = 0;
  for(uint16_t i = 0; i < tag_count(); i++){
    const tag_config_t* tag = tag_get_at(i);
    if(tag != NULL && tag->source == TAG_SOURCE_MODBUS && tag->access != TAG_ACCESS_WRITE_ONLY){
      busReadTags++;
    }
  }
  gMaxAgeMs = acquisition_max_age_ms(gAcqScanInterval, busReadTags, modbusTimeoutMs);

  if(gAcqResponseQueue == NULL) gAcqResponseQueue = xQueueCreate(30, sizeof(protocol_response_t));
  if(gAcqResponseQueue == NULL){
    LOG_ERROR(MODULE, "Failed to create response queue");
    return SYS_ERR_NO_MEMORY;
  }

  gAcqState = ACQ_STATE_INITIALIZED;
  LOG_INFO(MODULE, "Initialize success (scan %lu ms, values invalid after %lu ms without a reply)",
           (unsigned long)gAcqScanInterval, (unsigned long)gMaxAgeMs);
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
