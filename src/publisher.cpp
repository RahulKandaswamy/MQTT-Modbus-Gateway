#include "publisher.h"
#include <string.h>
#include <ArduinoJson.h>
#include "tag_runtime.h"
#include "mqtt_service.h"
#include "logger.h"
#include "system_task.h"
#include "system_watch.h"

#define MODULE "PUBLISHER"

/* Bound for publisher_stop(). The interval sleep is interruptible
 * (system_task_wait) and the run flag is checked before every tag, so a stop
 * waits for at most one tag: tag_runtime lock (held for microseconds), one
 * JSON build, and one mqtt_publish(), which blocks up to
 * MQTT_PUBLISH_QUEUE_TIMEOUT_MS (500 ms) when the MQTT TX queue is full.
 * 500 ms + 4x margin for scheduling on a busy core 1. */
#define PUBLISHER_STOP_TIMEOUT_MS 2000u

static_assert(PUBLISHER_STOP_TIMEOUT_MS >= 2 * MQTT_PUBLISH_QUEUE_TIMEOUT_MS,
              "publisher stop timeout must cover one blocked mqtt_publish()");

/* Log lines in the longest gap of one tag: a full MQTT TX queue logs "Failed
 * to post message" (mqtt_service) and "Failed to post mqtt message" (here);
 * the other paths log at most two as well (a failed JSON build: build_message
 * plus "Failed to build message"; MQTT not accepting: "Invalid state" plus
 * "pass skipped"; a lock timeout: one rate-limited line). Each is counted as a
 * logger mutex wait plus one blocked HWCDC write (default tx timeout 100 ms,
 * the same as LOGGER_LOCK_TIMEOUT_MS). */
#define PUBLISHER_LOG_LINES_PER_GAP 2u

/* Software watchdog (ISS-005): beats per tag and per 1 s wait slice; longest
 * gap is one tag: the tag_runtime lock (normally us, bounded to
 * TAG_RUNTIME_LOCK_TIMEOUT_MS = 1 s) + JSON (us) + one 500 ms mqtt_publish() +
 * two log lines = 1.9 s. 10 s is more than 5x that. */
#define PUBLISHER_WATCH_BUDGET_MS 10000u

static_assert(PUBLISHER_WATCH_BUDGET_MS >=
                  3u * (TAG_RUNTIME_LOCK_TIMEOUT_MS + MQTT_PUBLISH_QUEUE_TIMEOUT_MS +
                        PUBLISHER_LOG_LINES_PER_GAP * 2u * LOGGER_LOCK_TIMEOUT_MS),
              "publisher watchdog budget must be 3x one tag: lock wait, blocked mqtt_publish(), log lines");
static_assert(PUBLISHER_WATCH_BUDGET_MS > PUBLISHER_STOP_TIMEOUT_MS,
              "a stop that publisher_stop() still waits for must not trip the watchdog");
static_assert(PUBLISHER_WATCH_BUDGET_MS >= SYSTEM_WATCH_MIN_BUDGET_MS &&
              PUBLISHER_WATCH_BUDGET_MS <= SYSTEM_WATCH_MAX_BUDGET_MS,
              "system_task_set_watch rejects this budget");

static publisher_config_t gConfig;
static publisher_state_t gState = PUBLISHER_STATE_DEINITIALIZED;
static system_task_t gTask;

/* Interval in ticks without overflow (publishIntervalMs may be up to UINT32_MAX;
 * pdMS_TO_TICKS multiplies in 32 bits). Capped below portMAX_DELAY. */
static TickType_t interval_ticks(uint32_t ms){
  uint64_t ticks = ((uint64_t)ms * (uint64_t)configTICK_RATE_HZ) / 1000u;
  if(ticks >= (uint64_t)portMAX_DELAY) ticks = (uint64_t)portMAX_DELAY - 1u;
  return (TickType_t)ticks;
}

sys_status_t build_message(const tag_runtime_t* tag, mqtt_msg_t* msg){
  if(tag == NULL || msg == NULL){
    LOG_ERROR(MODULE, "Invalid params");
    return SYS_ERR_INVALID_PARAM;
  }

  if(tag->config == NULL){
    LOG_ERROR(MODULE, "Invalid config");
    return SYS_ERR_INVALID_PARAM;
  }

  strncpy(msg->topic, tag->config->topic, sizeof(msg->topic)-1);
  msg->topic[sizeof(msg->topic)-1] = '\0';
  msg->qos = 1;
  msg->retain = false;

  StaticJsonDocument<256> doc;
  doc["id"] = tag->config->tagId;
  doc["ts"]  = tag->timestamp;
  doc["type"] = "telemetry";

  switch(tag->config->dataType){
    case TAG_BOOL:
      doc["value"] = tag->value.bv;
      break;

    case TAG_UINT16:
      doc["value"] = tag->value.u16v;
      break;

    case TAG_INT16:
      doc["value"] = tag->value.i16v;
      break;

    case TAG_UINT32:
      doc["value"] = tag->value.u32v;
      break;

    case TAG_INT32:
      doc["value"] = tag->value.i32v;
      break;

    case TAG_FLOAT32:
      doc["value"] = tag->value.f32v;
      break;

    case TAG_STRING:
      doc["value"] = tag->value.strv;
      break;

    default:
      return SYS_ERR_INVALID_PARAM;
  }

  msg->len = serializeJson(doc, msg->payload, sizeof(msg->payload));
  if(msg->len == 0){
    LOG_ERROR(MODULE, "Failed to serialize message");
    return SYS_ERR_FAIL;
  }

  return SYS_OK;
}

// Runs under system_task (ISS-006): tests the task's run flag, never gState,
// which a quick stop->start sets back to RUNNING.
static void publisherTask(void *pv){
  LOG_INFO(MODULE, "Task started");
  tag_runtime_t localTag;
  mqtt_msg_t msg;

  while (system_task_should_run(&gTask)){
    for (uint16_t i = 0; i < tag_count(); i++){
      // One pass can take up to tag_count() x 500 ms when the MQTT queue is
      // full: check before every tag so a stop waits for one tag at most.
      if (!system_task_should_run(&gTask)) break;

      tag_runtime_t* runtimeTag = tag_runtime_get_at(i);
      if (runtimeTag == NULL) continue;
      if (runtimeTag->config->topicType != TAG_TOPIC_TYPE_PUBLISH) continue;
      
      memset(&msg, 0, sizeof(msg));
      memset(&localTag, 0, sizeof(localTag));

      if(tag_runtime_lock() != SYS_OK) continue;
      // The unlocks below cannot fail: tag_runtime_lock() just returned SYS_OK
      // in this task (initialised, and this task holds the mutex).
      if (!runtimeTag->valid){
        (void)tag_runtime_unlock();
        continue;
      }
      memcpy(&localTag, runtimeTag, sizeof(tag_runtime_t));
      (void)tag_runtime_unlock();
      
      if(build_message(&localTag, &msg) != SYS_OK){
        LOG_ERROR(MODULE, "Failed to build message");
        continue;
      }

      sys_status_t st = mqtt_publish(&msg);
      if(st == SYS_ERR_INVALID_STATE){
        // MQTT not running or stopping: the rest of this pass would fail the same way.
        LOG_WARN(MODULE, "MQTT not accepting messages, pass skipped");
        break;
      }
      if(st != SYS_OK){
        LOG_ERROR(MODULE, "Failed to post mqtt message");
      }
    }
    // Interruptible sleep: publisher_stop() wakes it at once.
    if (!system_task_wait(&gTask, interval_ticks(gConfig.publishIntervalMs))) break;
  }

  LOG_INFO(MODULE, "Task stopped");
  // Returning ends the task (system_task_exit), which releases publisher_stop().
}

publisher_state_t publisher_get_state(void){
  return gState;
}

sys_status_t publisher_init(const publisher_config_t *cfg){
  if (gState != PUBLISHER_STATE_DEINITIALIZED){
    LOG_ERROR(MODULE, "Invalid state");
    return SYS_ERR_INVALID_STATE;
  }

  if (cfg == NULL){
    LOG_ERROR(MODULE, "Invalid params");
    return SYS_ERR_INVALID_PARAM;
  }

  // INVALID_STATE = already initialised by an earlier init attempt that failed later on.
  sys_status_t st = system_task_init(&gTask);
  if (st != SYS_OK && st != SYS_ERR_INVALID_STATE){
    LOG_ERROR(MODULE, "Task init failed (%d)", (int)st);
    return st;
  }
  st = system_task_set_watch(&gTask, PUBLISHER_WATCH_BUDGET_MS);
  if (st != SYS_OK){
    LOG_WARN(MODULE, "Watchdog not set (%d): runs unwatched", (int)st);
  }

  memcpy(&gConfig, cfg, sizeof(gConfig));

  gState = PUBLISHER_STATE_INITIALIZED;
  LOG_INFO(MODULE, "Initialize success");
  return SYS_OK;
}

sys_status_t publisher_start(void){
  if (gState != PUBLISHER_STATE_INITIALIZED && gState != PUBLISHER_STATE_STOPPED){
    LOG_ERROR(MODULE, "Invalid state");
    return SYS_ERR_INVALID_STATE;
  }

  LOG_INFO(MODULE, "Starting...");

  // Refused (INVALID_STATE) while a previous task is still alive or stopping.
  sys_status_t st = system_task_start(&gTask, publisherTask, "publisher", 4096, 5, 1, NULL);
  if(st != SYS_OK){
    LOG_ERROR(MODULE, "Failed to start task (%d)", (int)st);
    return st;
  }

  gState = PUBLISHER_STATE_RUNNING;
  return SYS_OK;
}

sys_status_t publisher_stop(void){
  if(gState == PUBLISHER_STATE_INITIALIZED || gState == PUBLISHER_STATE_STOPPED){
    return SYS_OK;  // nothing running: stop is idempotent
  }
  if(gState != PUBLISHER_STATE_RUNNING){
    LOG_ERROR(MODULE, "Invalid state");
    return SYS_ERR_INVALID_STATE;
  }

  LOG_INFO(MODULE, "Stopping...");
  sys_status_t st = system_task_stop(&gTask, PUBLISHER_STOP_TIMEOUT_MS);
  if(st != SYS_OK){
    // State stays RUNNING (task still stopping, start refused): call stop() again.
    LOG_ERROR(MODULE, "Stop failed (%d), retry stop", (int)st);
    return st;
  }

  gState = PUBLISHER_STATE_STOPPED;
  LOG_INFO(MODULE, "Stopped");
  return SYS_OK;
}