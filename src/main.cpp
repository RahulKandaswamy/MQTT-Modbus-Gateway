/**
 * @file main.cpp
 * @brief Application entry point and service lifecycle mediator.
 *
 * Boot runs one ordered step table through the host-tested runner in
 * system_boot.cpp:
 *  - RECOVERY group: logger, config, event loop, Wi-Fi and the web portal.
 *    These come first so the setup hotspot and portal are up even if every
 *    field service fails.
 *  - FIELD group: tag runtime, Modbus, dispatcher, acquisition, publisher,
 *    subscriber, MQTT. Failures are recorded and logged, never fatal; a start
 *    step is skipped if the init it depends on failed.
 * Faults are readable via system_get_boot_status() (system_boot.h).
 *
 * After boot, app_event_handler starts/stops MQTT and the publisher/subscriber
 * on network and broker state changes.
 */
#include <Arduino.h>
#include <stdarg.h>
#include <stdio.h>
#include "logger.h"
#include "tag_registry.h"
#include "tag_runtime.h"
#include "system_err.h"
#include "acquisition.h"
#include "wifi_service.h"
#include "mqtt_service.h"
#include "modbus_service.h"
#include "protocol_dispatcher.h"
#include "system_events.h"
#include "event_service.h"
#include "publisher.h"
#include "subscriber.h"
#include "alert_service.h"
#include "config_service.h"
#include "system_service.h"
#include "system_boot.h"

#define MODULE "APP"

// Delay before restarting when a RECOVERY step runs out of memory, so the log
// line can be read on the serial console.
#define BOOT_OOM_RESTART_DELAY_MS 5000UL

static bool gLoggerReady = false;

/**
 * @brief Logs through the logger, or straight to Serial if logger_init failed.
 * Only used during boot (setup() context).
 */
static void boot_log(log_level_t level, const char* fmt, ...){
  char msg[240]; // logger_log formats into 256 bytes
  va_list args;
  va_start(args, fmt);
  vsnprintf(msg, sizeof(msg), fmt, args);
  va_end(args);

  if(gLoggerReady){
    logger_log(level, MODULE, "%s", msg);
    return;
  }
  const char* levelStr = (level == LOG_LEVEL_ERROR) ? "ERROR" : (level == LOG_LEVEL_WARN) ? "WARN" : "INFO";
  Serial.printf("[%s] [%s] %s\n", levelStr, MODULE, msg);
}

/**
 * @brief Event handler coordinating network and MQTT state changes.
 *
 * Runs on the default event loop task: must not block. The start/stop calls
 * below return quickly (they only change state / create a task). A service
 * that failed to initialise at boot answers SYS_ERR_INVALID_STATE; that is
 * logged and otherwise ignored.
 */
static void app_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data){
  sys_status_t status;

  switch(id){
    case APP_EVENT_NETWORK_UP:
      LOG_INFO(MODULE, "Network Up, starting mqtt");
      status = mqtt_start();
      if(status != SYS_OK) LOG_WARN(MODULE, "MQTT not started (%d)", (int)status);
      break;

    case APP_EVENT_NETWORK_DOWN:
      LOG_INFO(MODULE, "Network Down, stopping mqtt");
      if(mqtt_get_state() == MQTT_STATE_RUNNING){
        status = mqtt_stop();
        if(status != SYS_OK) LOG_WARN(MODULE, "MQTT stop failed (%d)", (int)status);
      }
      break;

    case APP_EVENT_MQTT_CONNECTED:
      LOG_INFO(MODULE, "Connected to mqtt broker, starting publisher and subscriber");
      status = publisher_start();
      if(status != SYS_OK) LOG_WARN(MODULE, "Publisher not started (%d)", (int)status);
      status = subscriber_start();
      if(status != SYS_OK) LOG_WARN(MODULE, "Subscriber not started (%d)", (int)status);
      break;

    case APP_EVENT_MQTT_DISCONNECTED:
      LOG_WARN(MODULE, "Disconnected from mqtt broker, stopping publisher and subscriber");
      if(publisher_get_state() == PUBLISHER_STATE_RUNNING){
        status = publisher_stop();
        if(status != SYS_OK) LOG_WARN(MODULE, "Publisher stop failed (%d)", (int)status);
      }
      if(subscriber_get_state() == SUBSCRIBER_STATE_RUNNING){
        status = subscriber_stop();
        if(status != SYS_OK) LOG_WARN(MODULE, "Subscriber stop failed (%d)", (int)status);
      }
      break;

    case APP_EVENT_MODBUS_NETWORK_UP:
      LOG_INFO(MODULE, "Modbus network up");
      break;

    case APP_EVENT_MODBUS_NETWORK_DOWN:
      LOG_WARN(MODULE, "Modbus network down");
      break;

    default:
      break;
  }
}

/* ------------------------------------------------------------ boot steps */

static sys_status_t step_logger_init(void){
  sys_status_t status = logger_init();
  gLoggerReady = (status == SYS_OK);
  return status;
}

static sys_status_t step_config_init(void){ return config_init(); }
static sys_status_t step_event_init(void){ return event_init(); }

static sys_status_t step_event_register(void){
  return event_register(APP_EVENTS, ESP_EVENT_ANY_ID, app_event_handler, NULL);
}

static sys_status_t step_wifi_init(void){ return wifi_init(config_get_wifi()); }

static sys_status_t step_web_server_init(void){
  const portal_config_t* cfg = config_get_portal();
  if(cfg == NULL) return SYS_ERR_INVALID_PARAM; // web_server_init does not check
  return web_server_init(cfg);
}

static sys_status_t step_wifi_start(void){ return wifi_start(); }
static sys_status_t step_web_server_start(void){ return web_server_start(); }

static sys_status_t step_tag_runtime_init(void){ return tag_runtime_init(); }
static sys_status_t step_modbus_init(void){ return modbus_init(config_get_modbus()); }
static sys_status_t step_dispatcher_init(void){ return protocol_dispatcher_init(); }
static sys_status_t step_acquisition_init(void){ return acquisition_init(config_get_acq()); }
static sys_status_t step_publisher_init(void){ return publisher_init(config_get_publisher()); }
static sys_status_t step_subscriber_init(void){ return subscriber_init(); }
static sys_status_t step_mqtt_init(void){ return mqtt_init(config_get_mqtt()); }
static sys_status_t step_dispatcher_start(void){ return protocol_dispatcher_start(); }
static sys_status_t step_acquisition_start(void){ return acquisition_start(); }
// static sys_status_t step_alert_init(void){ return alert_init(); }
// static sys_status_t step_alert_start(void){ return alert_start(); }

// Names are what the portal shows; keep them < SYSTEM_BOOT_STEP_NAME_LEN chars.
static const boot_step_t kBootSteps[] = {
  // RECOVERY: must come up so the device can be reached without USB.
  {"logger init",            BOOT_GROUP_RECOVERY, step_logger_init,       {NULL, NULL}},
  {"config init",            BOOT_GROUP_RECOVERY, step_config_init,       {NULL, NULL}},
  {"event init",             BOOT_GROUP_RECOVERY, step_event_init,        {NULL, NULL}},
  {"event handler register", BOOT_GROUP_RECOVERY, step_event_register,    {"event init", NULL}},
  {"wifi init",              BOOT_GROUP_RECOVERY, step_wifi_init,         {NULL, NULL}},
  {"web server init",        BOOT_GROUP_RECOVERY, step_web_server_init,   {NULL, NULL}},
  {"wifi start",             BOOT_GROUP_RECOVERY, step_wifi_start,        {"wifi init", NULL}},
  {"web server start",       BOOT_GROUP_RECOVERY, step_web_server_start,  {"web server init", NULL}},

  // FIELD: may fail; the portal keeps running.
  // {"alert init",          BOOT_GROUP_FIELD,    step_alert_init,        {NULL, NULL}},
  {"tag runtime init",       BOOT_GROUP_FIELD,    step_tag_runtime_init,  {NULL, NULL}},
  {"modbus init",            BOOT_GROUP_FIELD,    step_modbus_init,       {NULL, NULL}},
  {"dispatcher init",        BOOT_GROUP_FIELD,    step_dispatcher_init,   {NULL, NULL}},
  {"acquisition init",       BOOT_GROUP_FIELD,    step_acquisition_init,  {NULL, NULL}},
  {"publisher init",         BOOT_GROUP_FIELD,    step_publisher_init,    {NULL, NULL}},
  {"subscriber init",        BOOT_GROUP_FIELD,    step_subscriber_init,   {NULL, NULL}},
  {"mqtt init",              BOOT_GROUP_FIELD,    step_mqtt_init,         {NULL, NULL}},
  // {"alert start",         BOOT_GROUP_FIELD,    step_alert_start,       {"alert init", NULL}},
  {"dispatcher start",       BOOT_GROUP_FIELD,    step_dispatcher_start,  {"dispatcher init", NULL}},
  {"acquisition start",      BOOT_GROUP_FIELD,    step_acquisition_start, {"acquisition init", "dispatcher start"}},
};

/**
 * @brief Called by the runner after each step. Logs failures; restarts if a
 * RECOVERY step ran out of memory (the portal cannot run without it).
 * Runs in setup() context, so the delay is acceptable here.
 */
static void boot_step_result(const boot_step_t* step, sys_status_t status, bool skipped){
  if(status == SYS_OK) return;

  const char* group = (step->group == BOOT_GROUP_RECOVERY) ? "recovery" : "field";
  if(skipped){
    boot_log(LOG_LEVEL_WARN, "Boot step '%s' (%s) skipped: dependency not available", step->name, group);
    return;
  }
  boot_log(LOG_LEVEL_ERROR, "Boot step '%s' (%s) failed (%d)", step->name, group, (int)status);

  if(step->group == BOOT_GROUP_RECOVERY && status == SYS_ERR_NO_MEMORY){
    boot_log(LOG_LEVEL_ERROR, "Out of heap memory in '%s': portal cannot run", step->name);
    boot_log(LOG_LEVEL_ERROR, "Restarting in %lu ms", BOOT_OOM_RESTART_DELAY_MS);
    delay(BOOT_OOM_RESTART_DELAY_MS);
    esp_restart();
  }
}

/**
 * @brief Logs one summary line of the recorded boot faults.
 */
static void boot_log_fault_summary(const system_boot_status_t* bs){
  char line[180];
  size_t used = 0;
  line[0] = '\0';

  for(uint8_t i = 0; i < bs->faultCount && used < sizeof(line); i++){
    const system_boot_fault_t* f = &bs->faults[i];
    int n;
    if(f->skipped){
      n = snprintf(line + used, sizeof(line) - used, "%s%s(skipped)", i ? ", " : "", f->step);
    } else {
      n = snprintf(line + used, sizeof(line) - used, "%s%s(%d)", i ? ", " : "", f->step, (int)f->status);
    }
    if(n < 0) break;
    used += (size_t)n;
  }
  if(used >= sizeof(line)) used = sizeof(line) - 1; // truncated by snprintf

  unsigned notStored = (unsigned)(bs->faultTotal - bs->faultCount);
  if(notStored > 0){
    boot_log(LOG_LEVEL_WARN, "Boot faults: %s (+%u more)", line, notStored);
  } else {
    boot_log(LOG_LEVEL_WARN, "Boot faults: %s", line);
  }
}

void setup(){
  system_boot_reset();
  bool recoveryFailed = system_boot_run(kBootSteps, sizeof(kBootSteps) / sizeof(kBootSteps[0]),
                                        boot_step_result);

  const config_status_t* cs = config_get_status();
  if(cs != NULL && config_has_faults(cs)){
    boot_log(LOG_LEVEL_WARN, "Config has faults (%u): system %s, tags %s, %u tags loaded, %u skipped",
             (unsigned)cs->faultTotal,
             cs->systemSource == CONFIG_SOURCE_DEFAULTS ? "defaults" : "file",
             cs->tagsSource == CONFIG_SOURCE_DEFAULTS ? "defaults" : "file",
             (unsigned)cs->tagsLoaded, (unsigned)cs->tagsSkipped);
  }

  const system_boot_status_t* bs = system_get_boot_status();
  if(!bs->degraded){
    boot_log(LOG_LEVEL_INFO, "Boot complete");
    return;
  }

  boot_log_fault_summary(bs);
  if(recoveryFailed){
    boot_log(LOG_LEVEL_ERROR, "Recovery services incomplete: hotspot/portal may be unavailable");
  }
  sys_status_t status = event_post(APP_EVENTS, APP_EVENT_SYSTEM_FAULT, NULL, 0);
  if(status != SYS_OK){
    boot_log(LOG_LEVEL_WARN, "System fault event not posted (%d)", (int)status);
  }
  boot_log(LOG_LEVEL_WARN, "Boot complete (degraded: %u faults)", (unsigned)bs->faultTotal);
}

void loop(){}
