/**
 * @file main.cpp
 * @brief Application entry point and service lifecycle mediator.
 *
 * Boot runs one ordered step table (system_boot_table.cpp, order host-tested)
 * through the host-tested runner in system_boot.cpp; this file only binds
 * each step to its function and does the logging / restart.
 *  - RECOVERY group: logger, config, event loop, Wi-Fi (hotspot) and the web
 *    portal, then "wifi start" (STA) after all FIELD inits. A FIELD failure
 *    never stops a RECOVERY step.
 *  - FIELD group: tag runtime, Modbus, dispatcher, acquisition, publisher,
 *    subscriber, MQTT. Failures are recorded and logged, never fatal; a start
 *    step is skipped if the init it depends on failed.
 * Faults are readable via system_get_boot_status() (system_boot.h);
 * system_boot_is_complete() turns true once the list is final.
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
#include "system_boot_table.h"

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

/**
 * @brief Binds a boot table entry (system_boot_table.cpp, host-tested order)
 * to its function. No default case: -Wswitch flags a new id without a binding.
 * An unbound id returns NULL, which the runner records as SYS_ERR_INVALID_PARAM.
 */
static boot_step_fn_t boot_step_fn(boot_step_id_t id){
  switch(id){
    case BOOT_STEP_LOGGER_INIT:       return step_logger_init;
    case BOOT_STEP_CONFIG_INIT:       return step_config_init;
    case BOOT_STEP_EVENT_INIT:        return step_event_init;
    case BOOT_STEP_EVENT_REGISTER:    return step_event_register;
    case BOOT_STEP_WIFI_INIT:         return step_wifi_init;
    case BOOT_STEP_WEB_SERVER_INIT:   return step_web_server_init;
    case BOOT_STEP_WEB_SERVER_START:  return step_web_server_start;
    case BOOT_STEP_TAG_RUNTIME_INIT:  return step_tag_runtime_init;
    case BOOT_STEP_MODBUS_INIT:       return step_modbus_init;
    case BOOT_STEP_DISPATCHER_INIT:   return step_dispatcher_init;
    case BOOT_STEP_ACQUISITION_INIT:  return step_acquisition_init;
    case BOOT_STEP_PUBLISHER_INIT:    return step_publisher_init;
    case BOOT_STEP_SUBSCRIBER_INIT:   return step_subscriber_init;
    case BOOT_STEP_MQTT_INIT:         return step_mqtt_init;
    case BOOT_STEP_WIFI_START:        return step_wifi_start;
    case BOOT_STEP_DISPATCHER_START:  return step_dispatcher_start;
    case BOOT_STEP_ACQUISITION_START: return step_acquisition_start;
    case BOOT_STEP_COUNT:             break;
  }
  return NULL;
}

// Runnable copy of the descriptor table, built once in setup().
static boot_step_t gBootSteps[BOOT_STEP_COUNT];

/**
 * @brief Fills gBootSteps from the descriptor table. Returns the step count.
 * Binding is by each entry's id, so it does not depend on table position.
 */
static size_t boot_build_steps(void){
  size_t count = 0;
  const boot_step_desc_t* table = system_boot_table(&count);
  if(count > BOOT_STEP_COUNT) count = BOOT_STEP_COUNT; // cannot happen: static_assert in the table

  for(size_t i = 0; i < count; i++){
    gBootSteps[i].name = table[i].name;
    gBootSteps[i].group = table[i].group;
    gBootSteps[i].fn = boot_step_fn(table[i].id);
    for(size_t d = 0; d < BOOT_MAX_DEPS; d++) gBootSteps[i].dependsOn[d] = table[i].dependsOn[d];
  }
  return count;
}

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
  size_t stepCount = boot_build_steps();
  bool recoveryFailed = system_boot_run(gBootSteps, stepCount, boot_step_result);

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
    system_boot_mark_complete();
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
  system_boot_mark_complete();
}

void loop(){}
