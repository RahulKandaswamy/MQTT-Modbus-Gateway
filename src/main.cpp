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
 *    subscriber, MQTT, then the supervisor. Failures are recorded and logged,
 *    never fatal; a start step is skipped if the init it depends on failed.
 * Faults are readable via system_get_boot_status() (system_boot.h);
 * system_boot_is_complete() turns true once the list is final.
 *
 * Safe mode (ISS-005): the "health record" step (right after the logger)
 * counts the boot and classifies the previous reset (system_health.h). After
 * SYSTEM_SAFE_MODE_CRASH_STREAK crashes in a row it decides safe mode, and the
 * field gate below keeps every FIELD step from running: only the RECOVERY
 * steps (hotspot, portal, Wi-Fi station) come up. From a streak of
 * SYSTEM_DEFAULTS_BOOT_CRASH_STREAK (ADR 0022) safe mode runs on built-in
 * defaults: "config init" does not read the files (system_health_defaults_boot()).
 * Every restart this firmware initiates goes through system_restart().
 *
 * Watchdogs (ISS-005): the "monitor start" step (right after "health record",
 * RECOVERY, also in safe mode) starts the health monitor (system_monitor.h).
 * setup() itself is watched as entry "boot": beaten after every step, removed
 * at the end. loop() subscribes core 1's idle task to the hardware task
 * watchdog and deletes the Arduino loopTask, so IDLE1 runs from then on.
 *
 * After boot, the supervisor task (system_supervisor.h, ADR 0010) is the only
 * caller of MQTT/publisher/subscriber start/stop; app_event_handler only
 * forwards network and broker state changes to it.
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
#include "system_health.h"
#include "system_supervisor.h"
#include "system_monitor.h"
#include "system_fault_inject.h"

#define MODULE "APP"

// Delay before restarting when a RECOVERY step runs out of memory, so the log
// line can be read on the serial console.
#define BOOT_OOM_RESTART_DELAY_MS 5000UL

// Software watchdog budget for setup(): the longest gap between two boot steps,
// i.e. the slowest single step. Expected: config init (LittleFS mount retry,
// possibly a format, parsing up to 256 KB of tags) a few seconds; the rest
// (Wi-Fi/web/Modbus init, task creation) well under a second; the OOM restart
// pause 5 s. 60 s leaves a wide margin, because a false trip counts as a crash
// (3 in a row = safe mode), and still ends a hung boot within a minute
// (restart note "health_watchdog (boot)").
#define BOOT_WATCH_BUDGET_MS 60000u

static system_watch_id_t gBootWatch = SYSTEM_WATCH_ID_NONE;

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
 * @brief Forwards application events; starts and stops nothing itself.
 *
 * Runs on the default event loop task (small stack, shared with Wi-Fi and
 * every other event): must not block. Network and broker changes go to
 * system_supervisor_notify(), which only wakes the supervisor task (no
 * logging, no waiting, harmless before the supervisor is started). The
 * supervisor reads the link state from the wifi / mqtt getters itself, so a
 * lost event costs at most one supervisor tick (ISS-040); it logs the changes
 * and does the blocking start/stop calls (ADR 0010). Modbus link changes are
 * log-only.
 */
static void app_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data){
  switch(id){
    case APP_EVENT_NETWORK_UP:
    case APP_EVENT_NETWORK_DOWN:
    case APP_EVENT_MQTT_CONNECTED:
    case APP_EVENT_MQTT_DISCONNECTED:
      system_supervisor_notify(id);
      break;

    case APP_EVENT_MODBUS_NETWORK_UP:
      LOG_INFO(MODULE, "Modbus bus back: a slave answers again");
      break;

    case APP_EVENT_MODBUS_NETWORK_DOWN:
      LOG_WARN(MODULE, "Modbus bus down: all slaves are down (cable, adapter or baud rate?)");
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

/**
 * @brief "health record" step: counts this boot, classifies the previous
 * reset, decides safe mode, and logs the outcome. Always SYS_OK: a storage
 * problem is reported (storageOk), it must not mark recovery as failed.
 */
static sys_status_t step_health_record(void){
  sys_status_t status = system_health_boot();
  if(status != SYS_OK){ // documented as always SYS_OK; log, never fail the step
    boot_log(LOG_LEVEL_WARN, "Health record returned %d", (int)status);
  }

  static system_health_snapshot_t h; // < 256 B (static_assert in system_health.cpp), off the loop task stack
  system_health_get(&h);
  const system_health_record_t* r = &h.record;
  boot_log(LOG_LEVEL_INFO, "Reset reason %s (%s), note %s; boot %lu, crashes %lu (streak %u), brownouts %lu, record from %s",
           system_reset_reason_name(h.resetReason), system_reset_class_name(h.resetClass),
           h.note.valid ? system_restart_cause_name(h.note.cause) : "-",
           (unsigned long)r->bootCount, (unsigned long)r->crashCount, (unsigned)r->crashStreak,
           (unsigned long)r->brownoutCount, system_health_source_name(h.recordSource));

  if(h.restartRecovered){
    // ISS-047: counted as planned, but the reset needed the RTC watchdog.
    boot_log(LOG_LEVEL_WARN, "Previous planned restart (%s%s%s) was finished by the RTC watchdog "
             "(failed ROM boot or hung shutdown): not counted as a crash",
             system_restart_cause_name(h.note.cause), h.note.detail[0] ? ", " : "", h.note.detail);
  }
  if(h.resetClass == SYSTEM_RESET_CLASS_CRASH){
    char what[SYSTEM_HEALTH_REASON_LEN];
    system_health_describe_crash(&r->lastCrash, what, sizeof(what));
    if(r->lastCrash.uptimeSec > 0){
      boot_log(LOG_LEVEL_WARN, "Previous boot crashed: %s, after about %lu s", what, (unsigned long)r->lastCrash.uptimeSec);
    } else {
      boot_log(LOG_LEVEL_WARN, "Previous boot crashed: %s", what);
    }
  }
  if(h.recordReset){
    boot_log(LOG_LEVEL_WARN, "Health record started from zero (first boot, or no valid stored record)");
  }
  if(!h.storageOk){
    boot_log(LOG_LEVEL_WARN, "Health record NVS error (%s): this boot's record is in RTC memory only (lost at power-off)",
             esp_err_to_name((esp_err_t)h.storageErr));
  }
  if(h.safeMode){
    boot_log(LOG_LEVEL_ERROR, "SAFE MODE: %s; field services not started; normal boot retry in %lu min",
             h.safeModeReason, (unsigned long)(SYSTEM_SAFE_MODE_RETRY_MS / 60000ULL));
  }
  if(h.streakLowered){
    // ADR 0022: one normal attempt with the files after a defaults boot.
    boot_log(LOG_LEVEL_WARN, "Previous boot ran on built-in defaults: trying the configuration files, crash streak "
             "lowered to %u (next crash: safe mode, the one after: defaults again)", (unsigned)r->crashStreak);
  }
  if(h.configDefaults){
    // ISS-042 / ADR 0022: config init will not read the files this boot.
    boot_log(LOG_LEVEL_WARN, "Crash streak %u: safe mode on built-in defaults, configuration files ignored "
             "(ADR 0022). Save the configuration in the portal to repair it.", (unsigned)r->crashStreak);
  }
  return SYS_OK;
}

/**
 * @brief Field gate for the runner: FIELD steps run unless this boot is in
 * safe mode (decided by the "health record" step, before any FIELD step).
 */
static bool boot_field_enabled(void){ return !system_health_safe_mode(); }

// Runs after "health record" (static_assert in system_boot_table.cpp): config
// asks system_health_defaults_boot() whether to skip the files (ADR 0022).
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
static sys_status_t step_supervisor_start(void){ return system_supervisor_start(); }
static sys_status_t step_monitor_start(void){ return system_monitor_start(); }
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
    case BOOT_STEP_HEALTH_RECORD:     return step_health_record;
    case BOOT_STEP_MONITOR_START:     return step_monitor_start;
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
    case BOOT_STEP_SUPERVISOR_START:  return step_supervisor_start;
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
 * Runs in setup() context, so the delay is acceptable here. The restart is
 * noted as BOOT_OOM, which counts as a crash for safe mode.
 */
static void boot_step_result(const boot_step_t* step, sys_status_t status, bool skipped){
  // The boot made progress: beat its watchdog entry (ISS-005). Not called
  // for FIELD steps kept back by the safe-mode gate; those take no time.
  if(gBootWatch != SYSTEM_WATCH_ID_NONE) (void)system_monitor_beat(gBootWatch);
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
    system_restart(SYSTEM_RESTART_BOOT_OOM, step->name);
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

/**
 * @brief Runs the boot table and logs the summary. One return path per outcome;
 * setup() wraps it with the boot watchdog entry.
 */
static void boot_run(void){
  system_boot_reset();
  size_t stepCount = boot_build_steps();
  bool recoveryFailed = system_boot_run_gated(gBootSteps, stepCount, boot_step_result, boot_field_enabled);

  const config_status_t* cs = config_get_status();
  if(cs != NULL && config_has_faults(cs)){
    boot_log(LOG_LEVEL_WARN, "Config has faults (%u): system %s, tags %s, %u tags loaded, %u skipped",
             (unsigned)cs->faultTotal,
             cs->systemSource == CONFIG_SOURCE_DEFAULTS ? "defaults" : "file",
             cs->tagsSource == CONFIG_SOURCE_DEFAULTS ? "defaults" : "file",
             (unsigned)cs->tagsLoaded, (unsigned)cs->tagsSkipped);
  }

  const system_boot_status_t* bs = system_get_boot_status();
  if(bs->safeMode){
    boot_log(LOG_LEVEL_ERROR, "SAFE MODE%s: %u field steps not run; hotspot, portal and Wi-Fi only",
             system_health_defaults_boot() ? " ON BUILT-IN DEFAULTS" : "", (unsigned)bs->notRunTotal);
  }
  if(!bs->degraded){
    boot_log(LOG_LEVEL_INFO, "Boot complete%s", bs->safeMode ? " (safe mode)" : "");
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
  boot_log(LOG_LEVEL_WARN, "Boot complete (degraded: %u faults%s)", (unsigned)bs->faultTotal,
           bs->safeMode ? ", safe mode" : "");
  system_boot_mark_complete();
}

void setup(){
  // Registered before the table runs; the monitor (started by the "monitor
  // start" step) checks it from then on. Without owner: only the step hook
  // beats it, by id. Registration cannot fail on an empty table; if it does,
  // boot runs unwatched (the logger is not up yet: straight to Serial).
  sys_status_t st = system_monitor_watch("boot", BOOT_WATCH_BUDGET_MS, &gBootWatch);
  if(st != SYS_OK){
    gBootWatch = SYSTEM_WATCH_ID_NONE;
    boot_log(LOG_LEVEL_WARN, "Boot watchdog not registered (%d)", (int)st);
  }

  boot_run();

  if(gBootWatch != SYSTEM_WATCH_ID_NONE){
    (void)system_monitor_unwatch(gBootWatch);
    gBootWatch = SYSTEM_WATCH_ID_NONE;
  }

  // Serial fault console for hardware tests (normal and safe mode). An empty
  // inline function unless built with GATEWAY_FAULT_INJECTION (fault env only).
  system_fault_inject_start();
}

/**
 * @brief Ends the Arduino loopTask after setup() (ISS-005).
 *
 * The core runs loop() back to back at priority 1 on core 1 (plus
 * serialEventRun(), which does nothing here: no serialEvent() is defined).
 * An empty loop() busy-loops and starves core 1's idle task, so IDLE1 could
 * not be on the hardware task watchdog. Every service runs in its own task;
 * nothing uses loopTask after setup() (no enableLoopWDT(), no serialEvent).
 * Deleting it also frees its 8 KB stack. loopTaskHandle in the core then
 * dangles; nothing of ours uses it.
 *
 * IDLE1 joins the hardware task watchdog here, not at "monitor start": until
 * now this task ran every boot step on core 1, and a long CPU-bound step could
 * have starved IDLE1 past the TWDT timeout (boot hangs are covered by the
 * "boot" software watchdog entry). From the next line on, nothing of ours
 * busy-loops at low priority on core 1. A failure is logged and reported
 * (idle1Watched); it changes nothing else.
 */
void loop(){
  (void)system_monitor_watch_idle1();
  vTaskDelete(NULL);
}
