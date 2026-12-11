#include "system_supervisor.h"

#include <Arduino.h>

#include "config_service.h"
#include "logger.h"
#include "mqtt_service.h"
#include "publisher.h"
#include "subscriber.h"
#include "system_events.h"
#include "system_supervisor_plan.h"
#include "system_task.h"
#include "wifi_service.h"

#define MODULE "SUPERVISOR"

/* FreeRTOS adapter for the supervisor decisions in system_supervisor_plan.h:
 * runs the reconcile pass on its own task (woken by app_event_handler or the
 * tick) and binds the pass to the link getters, the real start/stop functions
 * and the logger. */

#define SUPERVISOR_STACK_BYTES 4096u
#define SUPERVISOR_PRIORITY 5
#define SUPERVISOR_CORE 1
/* Warn once when the task's stack headroom drops below this. */
#define SUPERVISOR_STACK_WARN_BYTES 1024u
/* Software watchdog budget (ISS-005). A pass can block ~37 s in stops (ADR
 * 0011), but system_task_stop() beats the caller between 1 s slices, and every
 * pass starts with system_task_should_run(). What is left between two beats:
 * the 1 s wake-up wait, one start (task creation, ms), a few log lines
 * (USB-CDC, <= 100 ms each) and one stop slice (1 s). 15 s = more than 5x that,
 * still a quick restart if a start/stop call itself hangs. */
#define SUPERVISOR_WATCH_BUDGET_MS 15000u

static system_task_t gTask;
static bool gStarted = false; /* boot step only (setup() context) */

/* Wake-up for the supervisor task. NULL until system_supervisor_start() created
 * it; published with a release store, read with an acquire load. */
static SemaphoreHandle_t gWake = NULL;
static StaticSemaphore_t gWakeBuf;

/* Supervisor task only. */
static supervisor_t gSup;

void system_supervisor_notify(int32_t eventId){
  switch(eventId){
    case APP_EVENT_NETWORK_UP:
    case APP_EVENT_NETWORK_DOWN:
    case APP_EVENT_MQTT_CONNECTED:
    case APP_EVENT_MQTT_DISCONNECTED:
      break;
    default:
      return;
  }

  // The event carries no state (ISS-040): the pass reads the getters. Binary
  // semaphore, block time 0: never waits. Several gives before the task runs
  // collapse into one pass. Before system_supervisor_start() there is nothing
  // to wake; the first pass reads the getters anyway.
  SemaphoreHandle_t wake = __atomic_load_n(&gWake, __ATOMIC_ACQUIRE);
  if(wake != NULL) xSemaphoreGive(wake);
}

/* ------------------------------------------------------------ io binding */

/* The facts of one pass, straight from the modules (non-blocking getters, any
 * task). Each getter returns its (level, counter) pair consistently; the two
 * calls are not atomic together, so a change between them gives a mix of an
 * older network pair and a newer mqtt pair. That is harmless: it looks like
 * the two modules' events arriving in another order, which they never
 * guaranteed anyway (separate tasks); every action of the planner is a start
 * or stop the next pass re-checks, and the change that tore the read also
 * wakes the supervisor (or the tick does), so the next pass corrects it. */
static void io_read_facts(supervisor_facts_t* out, void*){
  wifi_get_link(&out->networkUp, &out->networkGen);
  mqtt_get_link(&out->mqttConnected, &out->mqttGen);
}

static supervisor_mod_state_t io_get_state(supervisor_service_id_t id, void*){
  switch(id){
    case SUPERVISOR_SVC_MQTT:
      switch(mqtt_get_state()){
        case MQTT_STATE_RUNNING: return SUPERVISOR_MOD_RUNNING;
        case MQTT_STATE_INITIALIZED:
        case MQTT_STATE_STOPPED: return SUPERVISOR_MOD_IDLE;
        case MQTT_STATE_DEINITIALIZED: break;
      }
      break;
    case SUPERVISOR_SVC_PUBLISHER:
      switch(publisher_get_state()){
        case PUBLISHER_STATE_RUNNING: return SUPERVISOR_MOD_RUNNING;
        case PUBLISHER_STATE_INITIALIZED:
        case PUBLISHER_STATE_STOPPED: return SUPERVISOR_MOD_IDLE;
        case PUBLISHER_STATE_DEINITIALIZED: break;
      }
      break;
    case SUPERVISOR_SVC_SUBSCRIBER:
      switch(subscriber_get_state()){
        case SUBSCRIBER_STATE_RUNNING: return SUPERVISOR_MOD_RUNNING;
        case SUBSCRIBER_STATE_INITIALIZED:
        case SUBSCRIBER_STATE_STOPPED: return SUPERVISOR_MOD_IDLE;
        case SUBSCRIBER_STATE_DEINITIALIZED: break;
      }
      break;
    case SUPERVISOR_SVC_COUNT:
      break;
  }
  return SUPERVISOR_MOD_UNINITIALISED;
}

static sys_status_t io_call(supervisor_service_id_t id, supervisor_op_t op, void*){
  bool start = (op == SUPERVISOR_OP_START);
  switch(id){
    case SUPERVISOR_SVC_MQTT:       return start ? mqtt_start() : mqtt_stop();
    case SUPERVISOR_SVC_PUBLISHER:  return start ? publisher_start() : publisher_stop();
    case SUPERVISOR_SVC_SUBSCRIBER: return start ? subscriber_start() : subscriber_stop();
    case SUPERVISOR_SVC_COUNT:      break;
  }
  return SYS_ERR_INVALID_PARAM;
}

static void io_report(const supervisor_report_t* r, void*){
  const char* name = system_supervisor_service_name(r->svc);
  const char* reason = system_supervisor_reason_name(r->reason);
  const char* opName = (r->op == SUPERVISOR_OP_START) ? "start" : "stop";

  switch(r->kind){
    case SUPERVISOR_REPORT_FACTS:
      LOG_INFO(MODULE, "Network %s (gen %lu), broker %s (gen %lu)",
               r->facts->networkUp ? "up" : "down", (unsigned long)r->facts->networkGen,
               r->facts->mqttConnected ? "connected" : "disconnected", (unsigned long)r->facts->mqttGen);
      break;
    case SUPERVISOR_REPORT_ACTION:
      if(r->reason == SUPERVISOR_REASON_RETRY_STOP){
        LOG_INFO(MODULE, "Stopping %s (retry stop, attempt %lu)", name, (unsigned long)r->failures + 1ul);
      } else if(r->reason == SUPERVISOR_REASON_BROKER_UNREACHABLE && r->op == SUPERVISOR_OP_STOP){
        LOG_WARN(MODULE, "No broker connection for %lu s with the network up: restarting %s",
                 (unsigned long)(SUPERVISOR_BROKER_RESTART_MS / 1000u), name);
      } else {
        LOG_INFO(MODULE, "%s %s (%s)", r->op == SUPERVISOR_OP_START ? "Starting" : "Stopping", name, reason);
      }
      break;
    case SUPERVISOR_REPORT_FAILED:
      if(r->op == SUPERVISOR_OP_STOP){
        LOG_ERROR(MODULE, "%s stop failed (%d), %lu in a row%s; retry next pass, start blocked",
                  name, (int)r->status, (unsigned long)r->failures, r->persistent ? ", PERSISTENT" : "");
      } else {
        LOG_ERROR(MODULE, "%s start failed (%d), %lu in a row%s; retry in %lu ms",
                  name, (int)r->status, (unsigned long)r->failures, r->persistent ? ", PERSISTENT" : "",
                  (unsigned long)system_supervisor_backoff_ms(r->failures));
      }
      break;
    case SUPERVISOR_REPORT_RECOVERED:
      LOG_INFO(MODULE, "%s %s succeeded after %lu failures", name, opName, (unsigned long)r->failures);
      break;
    case SUPERVISOR_REPORT_UNAVAILABLE:
      LOG_WARN(MODULE, "%s should run but is not initialised (boot step failed): not started", name);
      break;
  }
}

static const supervisor_io_t kIo = {io_read_facts, io_get_state, io_call, io_report, NULL};

/* ------------------------------------------------------------------ task */

static void supervisorTask(void*){
  LOG_INFO(MODULE, "Task started");
  bool stackWarned = false;

  while(system_task_should_run(&gTask)){
    // Reads the facts once (io_read_facts), then reconciles on that snapshot.
    system_supervisor_reconcile(&gSup, (uint32_t)millis(), &kIo);

    UBaseType_t freeBytes = uxTaskGetStackHighWaterMark(NULL); // bytes on ESP-IDF
    if(!stackWarned && freeBytes < SUPERVISOR_STACK_WARN_BYTES){
      LOG_WARN(MODULE, "Stack headroom low: %lu bytes", (unsigned long)freeBytes);
      stackWarned = true;
    }

    // Wake-up from notify() or the periodic tick. A give during the pass is
    // kept by the binary semaphore, so the next pass runs at once. A lost
    // event costs at most this tick: the next pass reads the getters anyway.
    xSemaphoreTake(gWake, pdMS_TO_TICKS(SUPERVISOR_TICK_MS));
  }
  LOG_INFO(MODULE, "Task stopped");
}

sys_status_t system_supervisor_start(void){
  if(gStarted){
    LOG_ERROR(MODULE, "Already started");
    return SYS_ERR_INVALID_STATE;
  }

  // INVALID_STATE = initialised by an earlier attempt whose task start failed.
  sys_status_t st = system_task_init(&gTask);
  if(st != SYS_OK && st != SYS_ERR_INVALID_STATE){
    LOG_ERROR(MODULE, "Task init failed (%d)", (int)st);
    return st;
  }
  st = system_task_set_watch(&gTask, SUPERVISOR_WATCH_BUDGET_MS);
  if(st != SYS_OK){
    LOG_WARN(MODULE, "Watchdog not set (%d): runs unwatched", (int)st);  // cannot fail after init
  }

  // The user's MQTT auto-reconnect setting decides whether a broker that stays
  // unreachable restarts mqtt (ISS-043). Config is read-only after boot.
  const mqtt_config_t* mqttCfg = config_get_mqtt();
  bool autoReconnect = (mqttCfg != NULL) && mqttCfg->autoReconnect;
  if(mqttCfg == NULL){
    LOG_WARN(MODULE, "No MQTT config: broker-unreachable restart off");
  }

  if(gWake == NULL){
    SemaphoreHandle_t wake = xSemaphoreCreateBinaryStatic(&gWakeBuf);
    if(wake == NULL){
      LOG_ERROR(MODULE, "Wake semaphore create failed");
      return SYS_ERR_FAIL;
    }
    system_supervisor_reset(&gSup);
    __atomic_store_n(&gWake, wake, __ATOMIC_RELEASE);
  }
  // No supervisor task runs yet (gStarted false), so gSup is not shared here.
  system_supervisor_set_mqtt_auto_reconnect(&gSup, autoReconnect);

  st = system_task_start(&gTask, supervisorTask, "supervisor", SUPERVISOR_STACK_BYTES,
                         SUPERVISOR_PRIORITY, SUPERVISOR_CORE, NULL);
  if(st != SYS_OK){
    LOG_ERROR(MODULE, "Failed to start task (%d)", (int)st);
    return st;
  }

  gStarted = true;
  if(autoReconnect){
    LOG_INFO(MODULE, "Started (tick %lu ms, mqtt auto-reconnect on: restart after %lu s without broker)",
             (unsigned long)SUPERVISOR_TICK_MS, (unsigned long)(SUPERVISOR_BROKER_RESTART_MS / 1000u));
  } else {
    LOG_INFO(MODULE, "Started (tick %lu ms, mqtt auto-reconnect off: no broker restart)",
             (unsigned long)SUPERVISOR_TICK_MS);
  }
  return SYS_OK;
}
