#include "subscriber.h"
#include "subscriber_command.h"
#include "subscriber_log_limit.h"
#include "logger.h"
#include "protocol_dispatcher.h"

#include "system_task.h"
#include "system_watch.h"

#define MODULE "SUBSCRIBER"

/* mqtt_service's onMessage stores the received length in mqtt_msg_t.len, capped
 * at MQTT_MAX_PAYLOAD_LENGTH when the payload did not fit; the decoder rejects
 * every len above SUBSCRIBER_CMD_MAX_PAYLOAD_LEN, so a cut payload is never
 * parsed. */
static_assert(SUBSCRIBER_CMD_MAX_PAYLOAD_LEN == MQTT_MAX_PAYLOAD_LENGTH - 1,
              "decoder limit must be exactly what fits in mqtt_msg_t.payload");

/* Rejected value as JSON text in the log line (truncated). */
#define SUBSCRIBER_DETAIL_LEN 32

/* Command queue receive timeout of the task loop: how long a stop request can go
 * unnoticed while no command arrives (stop() cannot wake a queue receive). */
#define SUBSCRIBER_RX_TIMEOUT_MS 1000u

/* protocol_dispatcher_post() blocks up to this long when the dispatcher queue
 * is full. Taken from the dispatcher, so raising its wait grows the stop and
 * watchdog math below (and the static_asserts fail if they no longer fit). */
#define SUBSCRIBER_DISPATCH_WAIT_MS PROTOCOL_DISPATCHER_POST_WAIT_MS

#define SUBSCRIBER_STOP_MARGIN_MS 2000u

/* Bound for subscriber_stop(). The task notices a stop within the longer of:
 *  - one command-loop iteration: up to two flush summary lines +
 *    SUBSCRIBER_RX_TIMEOUT_MS + JSON parse (us) + one WARN line or
 *    SUBSCRIBER_DISPATCH_WAIT_MS = about 2 s (a log line blocks at most
 *    2 x LOGGER_LOCK_TIMEOUT_MS);
 *  - one subscribe in the initial loop (the run flag is checked before every
 *    topic): esp_mqtt_client_subscribe() writes synchronously under the esp-mqtt
 *    API lock, up to MQTT_NETWORK_TIMEOUT_MS = 10 s.
 * 10 s + 2 s margin = 12 s. Not covered: a subscribe that first waits for the
 * esp-mqtt lock behind another network operation (up to 2x the network timeout);
 * stop() then returns SYS_ERR_TIMEOUT and can be called again. */
#define SUBSCRIBER_STOP_TIMEOUT_MS (MQTT_NETWORK_TIMEOUT_MS + SUBSCRIBER_STOP_MARGIN_MS)

static_assert(SUBSCRIBER_STOP_TIMEOUT_MS > SUBSCRIBER_RX_TIMEOUT_MS + SUBSCRIBER_DISPATCH_WAIT_MS,
              "subscriber stop timeout must cover one loop iteration");

/* Software watchdog (ISS-005): longest gap between two beats is one
 * mqtt_subscribe() that waits for the esp-mqtt lock behind another network
 * operation and then writes (2 x network timeout = 20 s); 30 s = 1.5x that. */
#define SUBSCRIBER_WATCH_BUDGET_MS 30000u

static_assert(SUBSCRIBER_WATCH_BUDGET_MS >= 2u * MQTT_NETWORK_TIMEOUT_MS + SUBSCRIBER_RX_TIMEOUT_MS +
                                            SUBSCRIBER_DISPATCH_WAIT_MS + SUBSCRIBER_STOP_MARGIN_MS,
              "subscriber watchdog budget must cover a subscribe queued behind another network operation");
static_assert(SUBSCRIBER_WATCH_BUDGET_MS > SUBSCRIBER_STOP_TIMEOUT_MS,
              "a stop that subscriber_stop() still waits for must not trip the watchdog");
static_assert(SUBSCRIBER_WATCH_BUDGET_MS >= SYSTEM_WATCH_MIN_BUDGET_MS &&
              SUBSCRIBER_WATCH_BUDGET_MS <= SYSTEM_WATCH_MAX_BUDGET_MS,
              "system_task_set_watch rejects this budget");

static QueueHandle_t gQueue = NULL;
static system_task_t gTask;

static subscriber_state_t gState = SUBSCRIBER_STATE_DEINITIALIZED;

/* WARN line limits (subscriber_log_limit.h). gRejectLog: subscriber task only,
 * no lock. gDropLog: queue-full drops in subscriber_post (esp-mqtt task) and
 * the flush (subscriber task): only under gDropMux, never logged inside it. */
static subscriber_log_limit_t gRejectLog;
static subscriber_log_slot_t gDropLog;
static portMUX_TYPE gDropMux = portMUX_INITIALIZER_UNLOCKED;

subscriber_state_t subscriber_get_state(){
  return gState;
}

sys_status_t subscriber_post(const mqtt_msg_t *msg){
  if(msg == NULL){
    LOG_ERROR(MODULE, "Invalid parameter");
    return SYS_ERR_INVALID_PARAM;
  }

  // The task's run flag, not gState: gState becomes RUNNING only after the task
  // was created and stays RUNNING during a stop, when nobody drains the queue.
  // False before init (gTask not initialised).
  if(!system_task_should_run(&gTask)){
    LOG_WARN(MODULE, "Subscriber not running");
    return SYS_ERR_INVALID_STATE;
  }

  // Called from the MQTT onMessage callback (esp-mqtt task): never block.
  if(xQueueSend(gQueue, msg, 0) != pdPASS){
    // Line limit (subscriber_log_limit.h): decided under a spinlock, logged after.
    uint32_t notLogged = 0;
    portENTER_CRITICAL(&gDropMux);
    bool log = subscriber_log_slot_hit(&gDropLog, millis(), &notLogged);
    portEXIT_CRITICAL(&gDropMux);
    if(log){
      if(notLogged > 0){
        LOG_WARN(MODULE, "Command queue full, message dropped: %s (%lu more dropped, not logged)",
                 msg->topic, (unsigned long)notLogged);
      } else {
        LOG_WARN(MODULE, "Command queue full, message dropped: %s", msg->topic);
      }
    }
    return SYS_ERR_FAIL;
  }

  return SYS_OK;
}

// One WARN per ignored/rejected command (ISS-013): tag, reason, value, topic,
// line-limited per tag (gRejectLog). notLogged: rejections of this tag left out
// since its last line.
static void log_rejected(const tag_config_t *tag, const char *topic, subscriber_cmd_result_t res,
                         const char *detail){
  uint32_t notLogged = 0;
  if(!subscriber_log_limit_hit(&gRejectLog, tag->tagId, res, millis(), &notLogged)) return;

  char more[48] = "";
  if(notLogged > 0){
    snprintf(more, sizeof(more), " (%lu more for this tag not logged)", (unsigned long)notLogged);
  }
  const char *name = tag->name != NULL ? tag->name : "?";
  const char *reason = subscriber_cmd_result_str(res);
  switch(res){
    case SUBSCRIBER_CMD_IGNORED_RETAINED:
      LOG_WARN(MODULE, "Command for %s ignored: %s, topic %s%s", name, reason, topic, more);
      break;
    case SUBSCRIBER_CMD_WRONG_TYPE:
    case SUBSCRIBER_CMD_NOT_INTEGER:
    case SUBSCRIBER_CMD_OUT_OF_RANGE:
      LOG_WARN(MODULE, "Command for %s rejected: %s %s for %s, topic %s%s", name, detail, reason,
               subscriber_cmd_type_name(tag->dataType), topic, more);
      break;
    case SUBSCRIBER_CMD_TOO_LONG:
      LOG_WARN(MODULE, "Command for %s rejected: %s (over %u bytes), topic %s%s", name, reason,
               (unsigned)SUBSCRIBER_CMD_MAX_PAYLOAD_LEN, topic, more);
      break;
    default:
      LOG_WARN(MODULE, "Command for %s rejected: %s, topic %s%s", name, reason, topic, more);
      break;
  }
}

static void log_unknown_topic(const char *topic){
  uint32_t notLogged = 0;
  if(!subscriber_log_limit_hit(&gRejectLog, SUBSCRIBER_LOG_KEY_UNKNOWN_TOPIC, SUBSCRIBER_CMD_OK,
                               millis(), &notLogged)) return;
  if(notLogged > 0){
    LOG_WARN(MODULE, "Command on unknown topic %s ignored (%lu more on unknown topics not logged)",
             topic, (unsigned long)notLogged);
  } else {
    LOG_WARN(MODULE, "Command on unknown topic %s ignored", topic);
  }
}

// Summary lines for counts that no later line would show (subscriber task,
// once per loop turn: at least every SUBSCRIBER_RX_TIMEOUT_MS). At most one
// line per call each, so a flood of summaries cannot form either.
static void flush_log_limits(void){
  uint32_t now = millis();
  uint32_t key = 0, notLogged = 0;
  subscriber_cmd_result_t last = SUBSCRIBER_CMD_OK;
  if(subscriber_log_limit_take_flush(&gRejectLog, now, &key, &notLogged, &last)){
    if(key == SUBSCRIBER_LOG_KEY_UNKNOWN_TOPIC){
      LOG_WARN(MODULE, "Commands on unknown topics: %lu more ignored, not logged",
               (unsigned long)notLogged);
    } else {
      const tag_config_t *tag = tag_find_by_id(key);
      const char *name = (tag != NULL && tag->name != NULL) ? tag->name : "?";
      LOG_WARN(MODULE, "Commands for %s: %lu more rejected, not logged (last: %s)", name,
               (unsigned long)notLogged, subscriber_cmd_result_str(last));
    }
  }

  bool dropFlush;
  portENTER_CRITICAL(&gDropMux);
  dropFlush = subscriber_log_slot_take_flush(&gDropLog, now, &notLogged);
  portEXIT_CRITICAL(&gDropMux);
  if(dropFlush){
    LOG_WARN(MODULE, "Command queue full: %lu more messages dropped, not logged",
             (unsigned long)notLogged);
  }
}

// Runs under system_task (ISS-006): tests the task's run flag, never gState,
// which a quick stop->start sets back to RUNNING.
static void subscriberTask(void *pv){
  mqtt_msg_t msg;

  LOG_INFO(MODULE, "Task started");
  // Each mqtt_subscribe() is synchronous under the esp-mqtt lock (up to the
  // network timeout, see SUBSCRIBER_STOP_TIMEOUT_MS): check the run flag per topic
  // (which also beats the watchdog, SUBSCRIBER_WATCH_BUDGET_MS).
  for(uint16_t i=0; i<tag_count(); i++){
    if(!system_task_should_run(&gTask)) break;
    const tag_config_t *tag = tag_get_at(i);
    if(tag->topicType == TAG_TOPIC_TYPE_SUBSCRIBE){
      sys_status_t status = mqtt_subscribe(tag->topic, 1);
      if(status != SYS_OK) LOG_ERROR(MODULE, "Failed to subscribe %s", tag->topic);
    }
  }

  while(system_task_should_run(&gTask)){
    flush_log_limits();
    if(xQueueReceive(gQueue, &msg, pdMS_TO_TICKS(SUBSCRIBER_RX_TIMEOUT_MS)) != pdPASS){
      continue;
    }

    const tag_config_t *tag = tag_find_by_topic(msg.topic);
    if(tag == NULL){
      log_unknown_topic(msg.topic);
      continue;
    }

    // All checks (command tag, retained per ADR 0019, payload, type and range)
    // are in subscriber_command_decode(); nothing reaches the bus otherwise.
    protocol_request_t request = {};
    request.operation = OP_WRITE;
    request.tag = tag;
    char detail[SUBSCRIBER_DETAIL_LEN];
    subscriber_cmd_result_t res = subscriber_command_decode(tag, msg.retain, msg.payload, msg.len,
                                                            &request.value, detail, sizeof(detail));
    if(res != SUBSCRIBER_CMD_OK){
      log_rejected(tag, msg.topic, res, detail);
      continue;
    }

    sys_status_t status = protocol_dispatcher_post(&request);
    if(status != SYS_OK){
      LOG_ERROR(MODULE, "Command for %s not dispatched (%d)", tag->name, (int)status);
      continue;
    }
    // One INFO per write comes from modbus_service ("Write to <tag> confirmed/failed").
    LOG_DEBUG(MODULE, "Command for %s dispatched", tag->name);
  }

  LOG_INFO(MODULE, "Task stopped");
  // Returning ends the task (system_task_exit), which releases subscriber_stop().
}

sys_status_t subscriber_init(){
  if(gState != SUBSCRIBER_STATE_DEINITIALIZED){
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
  st = system_task_set_watch(&gTask, SUBSCRIBER_WATCH_BUDGET_MS);
  if(st != SYS_OK){
    LOG_WARN(MODULE, "Watchdog not set (%d): runs unwatched", (int)st);
  }

  if(gQueue == NULL) gQueue = xQueueCreate(30, sizeof(mqtt_msg_t));
  if(gQueue == NULL){
    LOG_ERROR(MODULE, "Queue creation failed");
    return SYS_ERR_NO_MEMORY;
  }

  gState = SUBSCRIBER_STATE_INITIALIZED;
  LOG_INFO(MODULE, "Initialize success");
  return SYS_OK;
}

sys_status_t subscriber_start(){
  if(gState != SUBSCRIBER_STATE_INITIALIZED && gState != SUBSCRIBER_STATE_STOPPED){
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
  // Drop commands queued before the last stop: they must not reach the actuators
  // after a reconnect, possibly hours later. No producer runs now (subscriber_post
  // refuses while the run flag is false).
  xQueueReset(gQueue);

  sys_status_t st = system_task_start(&gTask, subscriberTask, "subscriber", 4096, 5, 1, NULL);
  if(st != SYS_OK){
    LOG_ERROR(MODULE, "Failed to start task (%d)", (int)st);
    return st;
  }

  gState = SUBSCRIBER_STATE_RUNNING;
  return SYS_OK;
}

sys_status_t subscriber_stop(){
  if(gState == SUBSCRIBER_STATE_INITIALIZED || gState == SUBSCRIBER_STATE_STOPPED){
    return SYS_OK;  // nothing running: stop is idempotent
  }
  if(gState != SUBSCRIBER_STATE_RUNNING){
    LOG_ERROR(MODULE, "Invalid state");
    return SYS_ERR_INVALID_STATE;
  }

  LOG_INFO(MODULE, "Stopping...");
  sys_status_t st = system_task_stop(&gTask, SUBSCRIBER_STOP_TIMEOUT_MS);
  if(st != SYS_OK){
    // State stays RUNNING (task still stopping, start refused): call stop() again.
    LOG_ERROR(MODULE, "Stop failed (%d), retry stop", (int)st);
    return st;
  }

  gState = SUBSCRIBER_STATE_STOPPED;
  LOG_INFO(MODULE, "Stopped");
  return SYS_OK;
}