#include "alert_service.h"
#include "logger.h"
#include "event_service.h"
#include "system_events.h"
#include "mqtt_service.h"
#include "system_task.h"
#include <ArduinoJson.h>
#include <string.h>

#define MODULE "ALERT-SVC"

typedef enum {
  ALERT_SEVERITY_INFO = 800,
  ALERT_SEVERITY_WARNING = 801,
  ALERT_SEVERITY_CRITICAL = 802
} alert_severity_t;

typedef struct {
  int32_t eventId;
  alert_severity_t severity;
  char message[64];
  uint32_t timestamp;
} alert_msg_t;

#define ALERT_QUEUE_WAIT_MS 500    // queue wait per loop: bounds how long stop() waits
#define ALERT_STOP_TIMEOUT_MS 2000 // > queue wait + one MQTT enqueue
// Software watchdog (ISS-005): the loop checks the run flag every <= 0.5 s
// queue wait + 3 log lines + one 500 ms MQTT enqueue.
#define ALERT_WATCH_BUDGET_MS 10000u

static QueueHandle_t gAlertQueue = NULL;
static system_task_t gAlertTask;
static bool gInitialized = false;
// Written by the controller task, read by the event loop handler.
static volatile bool gRunning = false;

// Helper to convert severity enum to string
static const char* severity_to_str(alert_severity_t severity) {
  switch (severity) {
    case ALERT_SEVERITY_INFO:     return "INFO";
    case ALERT_SEVERITY_WARNING:  return "WARNING";
    case ALERT_SEVERITY_CRITICAL: return "CRITICAL";
    default:                      return "UNKNOWN";
  }
}

// Maps incoming Event Loop events to human-readable Alert Messages
static bool event_to_alert(esp_event_base_t base, int32_t id, alert_severity_t* severity, char* message, size_t maxLen) {
  if (base == APP_EVENTS) {
    switch (id) {
      case APP_EVENT_SYSTEM_FAULT:
        *severity = ALERT_SEVERITY_CRITICAL;
        strncpy(message, "System: Critical internal software or configuration fault!", maxLen - 1);
        return true;

      default:
        return false;
    }
  }
  return false;
}

// Event Loop Handler (Runs inside the ESP Default Event Loop task context)
static void alert_event_handler(void* handler_args, esp_event_base_t event_base, int32_t event_id, void* event_data) {
  if (!gRunning || gAlertQueue == NULL) return;

  alert_msg_t alert = {};
  alert.eventId = event_id;
  alert.timestamp = millis();

  // Map the event. If the event is not alert-worthy, skip it.
  if (event_to_alert(event_base, event_id, &alert.severity, alert.message, sizeof(alert.message))) {
    // Send to Alert Task Queue immediately (0 block time)
    if (xQueueSend(gAlertQueue, &alert, 0) != pdPASS) {
      LOG_WARN(MODULE, "Alert queue full, dropping alert!");
    }
  }
}

// Alert Serial Logging and MQTT Publishing Task
static void alertTask(void* pvParameters) {
  LOG_INFO(MODULE, "Alert task started");
  alert_msg_t alert;
  mqtt_msg_t msg;

  while (system_task_should_run(&gAlertTask)) {
    // Short timeout so a stop request is seen within ALERT_QUEUE_WAIT_MS
    if (xQueueReceive(gAlertQueue, &alert, pdMS_TO_TICKS(ALERT_QUEUE_WAIT_MS)) == pdPASS) {
      const char* sevStr = severity_to_str(alert.severity);

      // 1. Log to local Serial Monitor with appropriate severity colors
      if (alert.severity == ALERT_SEVERITY_CRITICAL) {
        LOG_ERROR(MODULE, "[%s] %s", sevStr, alert.message);
      } 
      else if (alert.severity == ALERT_SEVERITY_WARNING) {
        LOG_WARN(MODULE, "[%s] %s", sevStr, alert.message);
      } 
      else {
        LOG_INFO(MODULE, "[%s] %s", sevStr, alert.message);
      }

      // 2. Format JSON and publish to MQTT
      StaticJsonDocument<256> doc;
      doc["type"] = "alert";
      doc["severity"] = sevStr;
      doc["message"] = alert.message;
      doc["ts"] = alert.timestamp;

      memset(&msg, 0, sizeof(msg));
      strncpy(msg.topic, "XP/TW-1/ALERTS", sizeof(msg.topic) - 1);
      msg.topic[sizeof(msg.topic) - 1] = '\0';
      msg.qos = 1;
      msg.retain = true;

      msg.len = serializeJson(doc, msg.payload, sizeof(msg.payload));
      if (msg.len > 0) {
        // Dispatched directly to the thread-safe MQTT Service queue!
        if (mqtt_publish(&msg) != SYS_OK) {
          LOG_ERROR(MODULE, "Failed to publish alert to MQTT broker");
        }
      }
    }
  }

  LOG_INFO(MODULE, "Alert task exiting");
  // Returning ends the task (system_task entry calls system_task_exit).
}

sys_status_t alert_init(void) {
  if (gInitialized) return SYS_ERR_INVALID_STATE;
  LOG_INFO(MODULE, "Initializing...");

  // INVALID_STATE: already initialised by an earlier alert_init that failed later.
  sys_status_t st = system_task_init(&gAlertTask);
  if (st != SYS_OK && st != SYS_ERR_INVALID_STATE) {
    LOG_ERROR(MODULE, "Failed to init task lifecycle (%d)", (int)st);
    return st;
  }
  if (system_task_set_watch(&gAlertTask, ALERT_WATCH_BUDGET_MS) != SYS_OK) {
    LOG_WARN(MODULE, "Watchdog not set: runs unwatched");
  }

  gAlertQueue = xQueueCreate(15, sizeof(alert_msg_t));
  if (gAlertQueue == NULL) {
    LOG_ERROR(MODULE, "Failed to create queue");
    return SYS_ERR_NO_MEMORY;
  }

  // Register for all application events
  if (event_register(APP_EVENTS, ESP_EVENT_ANY_ID, alert_event_handler, NULL) != SYS_OK) {
    LOG_ERROR(MODULE, "Failed to register event handlers");
    vQueueDelete(gAlertQueue);
    gAlertQueue = NULL;
    return SYS_ERR_FAIL;
  }

  gInitialized = true;
  LOG_INFO(MODULE, "Initialize success");
  return SYS_OK;
}

sys_status_t alert_start(void) {
  if (!gInitialized) return SYS_ERR_INVALID_STATE;
  LOG_INFO(MODULE, "Starting...");

  // Refused (INVALID_STATE) while an earlier task is running or still stopping.
  sys_status_t st = system_task_start(&gAlertTask, alertTask, "AlertTask", 4096, 5, 1, NULL);
  if (st != SYS_OK) {
    LOG_ERROR(MODULE, "Failed to start task (%d)", (int)st);
    return st;
  }

  gRunning = true;
  LOG_INFO(MODULE, "Started successfully");
  return SYS_OK;
}

// Waits up to ALERT_STOP_TIMEOUT_MS for the task to exit. Stopping a stopped
// service is a no-op (SYS_OK). SYS_ERR_TIMEOUT: the task is still alive;
// alert_start() refuses until a later alert_stop() succeeds.
sys_status_t alert_stop(void) {
  if (!gInitialized) return SYS_ERR_INVALID_STATE;
  if (system_task_phase(&gAlertTask) == SYSTEM_TASK_PHASE_IDLE) {
    gRunning = false;
    return SYS_OK;
  }
  LOG_INFO(MODULE, "Stopping...");

  gRunning = false;  // stop queueing new alerts
  sys_status_t st = system_task_stop(&gAlertTask, ALERT_STOP_TIMEOUT_MS);
  if (st != SYS_OK) {
    LOG_ERROR(MODULE, "Stop failed (%d)", (int)st);
    return st;
  }

  LOG_INFO(MODULE, "Stopped");
  return SYS_OK;
}