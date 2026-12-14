/* Serial fault-injection console for the ISS-005 hardware tests. Rules and
 * commands: include/system_fault_inject.h. Compiled only in the
 * fault-injection build; in every other build this file is empty. */
#ifdef GATEWAY_FAULT_INJECTION

#include "system_fault_inject.h"

#include <Arduino.h>
#include <esp_attr.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "logger.h"
#include "system_fault_arm.h"
#include "system_fault_drop.h"
#include "system_health.h"
#include "system_monitor.h"
#include "system_supervisor.h"

#define MODULE "FAULT"

#define FAULT_TASK_NAME "faultinj"
/* Parsing, one snprintf at a time, no shutdown handlers: "fault restart" runs
 * system_restart() on the esp_timer task (4 KB), like the portal reboot. */
#define FAULT_TASK_STACK_BYTES 3072u
#define FAULT_TASK_PRIORITY 1
#define FAULT_TASK_CORE 1
#define FAULT_POLL_MS 50u
/* Longest valid command: "fault drop-event mqtt-disconnected" = 34 chars
 * ("fault hang " + a 15-char task name = 26). */
#define FAULT_LINE_LEN 48u

/* Above every service (5) so it starves its core's idle task and services,
 * below the monitor (10) so the monitor keeps running on core 0. */
#define FAULT_SPIN_PRIORITY 6
#define FAULT_SPIN_STACK_BYTES 2048u
#define FAULT_SPIN_TASK_NAME "faultspin"

/* Lets the "FAULT:" line reach the host before the restart line. */
#define FAULT_RESTART_DELAY_US 200000

static_assert(FAULT_SPIN_PRIORITY > 5 && FAULT_SPIN_PRIORITY < SYSTEM_MONITOR_PRIORITY,
              "spin must starve services and idle, not the monitor");
static_assert(FAULT_LINE_LEN > sizeof("fault hang ") + configMAX_TASK_NAME_LEN, "line buffer too small");
static_assert(FAULT_LINE_LEN > sizeof("fault drop-event mqtt-disconnected"), "line buffer too small");

static esp_timer_handle_t gRestartTimer = NULL;

/* `fault crash-config` (ISS-042): survives every reset but a power loss
 * (system_fault_arm.h). Guarded by gArmMux: config init (setup()) reads it,
 * the console task writes it. */
static RTC_NOINIT_ATTR system_fault_arm_word_t sCrashConfigArm;
static portMUX_TYPE gArmMux = portMUX_INITIALIZER_UNLOCKED;
static bool gArmBootChecked = false; /* under gArmMux */

/* Once per boot, after the "health record" step: a boot after a power cycle
 * clears the arm (RTC garbage, or a word that survived a short power dip).
 * Returns false (nothing checked) before the health record step. */
static bool arm_boot_check(void){
  bool checked;
  portENTER_CRITICAL(&gArmMux);
  checked = gArmBootChecked;
  portEXIT_CRITICAL(&gArmMux);
  if(checked) return true;

  system_health_snapshot_t h; // < 256 B; callers: setup() (8 KB stack) or the console
  system_health_get(&h);
  if(!h.initialized) return false;
  bool power = (h.resetClass == SYSTEM_RESET_CLASS_POWER || h.resetClass == SYSTEM_RESET_CLASS_BROWNOUT);

  portENTER_CRITICAL(&gArmMux);
  if(!gArmBootChecked){
    system_fault_arm_word_t w = sCrashConfigArm;
    if(!system_fault_arm_is_set(&w, power)) system_fault_arm_set(&sCrashConfigArm, false);
    gArmBootChecked = true;
  }
  portEXIT_CRITICAL(&gArmMux);
  return true;
}

bool system_fault_crash_config_armed(void){
  if(!arm_boot_check()) return false;
  portENTER_CRITICAL(&gArmMux);
  system_fault_arm_word_t w = sCrashConfigArm;
  portEXIT_CRITICAL(&gArmMux);
  return system_fault_arm_is_set(&w, false);
}

/* ------------------------------------------------------------ output */

/* One "FAULT: ..." line straight to Serial (not the logger: a suspended task
 * may hold the logger mutex). Formatted on the stack, no heap. */
static void out(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
static void out(const char* fmt, ...){
  static const char kPrefix[] = "FAULT: ";
  char line[200];
  const size_t pre = sizeof(kPrefix) - 1u;
  memcpy(line, kPrefix, pre);
  const size_t room = sizeof(line) - pre - 1u; // keep one byte for '\n'
  va_list args;
  va_start(args, fmt);
  int n = vsnprintf(line + pre, room, fmt, args);
  va_end(args);
  if(n < 0) return;
  size_t len = pre + ((size_t)n < room ? (size_t)n : room - 1u);
  line[len++] = '\n';
  Serial.write((const uint8_t*)line, len);
}

static uint64_t uptime_ms(void){
  int64_t us = esp_timer_get_time();
  return us <= 0 ? 0u : (uint64_t)us / 1000u;
}

static unsigned long sec_left(uint64_t limitMs, uint64_t nowMs){
  if(nowMs >= limitMs) return 0ul;
  return (unsigned long)((limitMs - nowMs + 999u) / 1000u);
}

static unsigned long ms_ul(uint64_t ms){
  return ms > 0xFFFFFFFFull ? 0xFFFFFFFFul : (unsigned long)ms;
}

/* ------------------------------------------------------------ commands */

static void cmd_help(void){
  out("commands (fault-injection build only):");
  out("  fault help           this list");
  out("  fault status         reset record, safe mode, monitor, watch entries");
  out("  fault hang <task>    suspend a task by FreeRTOS name (e.g. acquisition, monitor)");
  out("  fault spin <0|1>     busy loop at priority %d on core 0 or 1 (starves IDLE)", FAULT_SPIN_PRIORITY);
  out("  fault panic          abort(): a crash");
  out("  fault restart        planned restart through system_restart(): not a crash");
  out("  fault drop-event <e> drop the next post of link event e (one-shot), e = network-up,");
  out("                       network-down, mqtt-connected, mqtt-disconnected, all-link; none disarms");
  out("  fault crash-config on|off  config panics before reading the files (survives crash resets,");
  out("                       cleared by off and by a power cycle); defaults from streak %u (crash in safe mode)",
      (unsigned)SYSTEM_DEFAULTS_BOOT_CRASH_STREAK);
}

static void cmd_crash_config(const char* arg){
  bool on;
  if(arg != NULL && strcmp(arg, "on") == 0){
    on = true;
  } else if(arg != NULL && strcmp(arg, "off") == 0){
    on = false;
  } else {
    out("usage: fault crash-config <on|off>");
    return;
  }
  if(!arm_boot_check()){ // cannot happen after setup(): the health record step ran
    out("refused: health record not initialised");
    return;
  }
  portENTER_CRITICAL(&gArmMux);
  system_fault_arm_set(&sCrashConfigArm, on);
  portEXIT_CRITICAL(&gArmMux);
  if(on){
    out("crash-config armed: the config module panics before reading the files from the next boot on "
        "(type 'fault restart' or 'fault panic' to start)");
    out("expect: normal boots crash, safe mode from streak %u, then from streak %u safe mode on built-in "
        "defaults (files not read, no panic), portal on the hotspot",
        (unsigned)SYSTEM_SAFE_MODE_CRASH_STREAK, (unsigned)SYSTEM_DEFAULTS_BOOT_CRASH_STREAK);
  } else {
    out("crash-config disarmed: the files are read normally again (after a defaults boot the next normal "
        "attempt lowers the crash streak to %u)", (unsigned)SYSTEM_SAFE_MODE_CRASH_STREAK);
  }
}

/* Armed drops as "mqtt-connected network-up" ("none" if nothing). */
static void armed_names(char* buf, size_t len){
  static const int32_t kIds[] = {SYSTEM_FAULT_DROP_ID_NETWORK_UP, SYSTEM_FAULT_DROP_ID_NETWORK_DOWN,
                                 SYSTEM_FAULT_DROP_ID_MQTT_CONNECTED, SYSTEM_FAULT_DROP_ID_MQTT_DISCONNECTED};
  uint32_t armed = system_fault_drop_armed();
  size_t used = 0;
  buf[0] = '\0';
  for(size_t i = 0; i < sizeof(kIds) / sizeof(kIds[0]); i++){
    if((armed & system_fault_drop_bit(kIds[i])) == 0u) continue;
    int n = snprintf(buf + used, len - used, "%s%s", used ? " " : "", system_fault_drop_name(kIds[i]));
    if(n < 0 || (size_t)n >= len - used) break;
    used += (size_t)n;
  }
  if(used == 0) snprintf(buf, len, "none");
}

static void cmd_drop_event(const char* arg){
  uint32_t mask = 0;
  if(system_fault_drop_parse(arg, &mask) != SYS_OK){
    out("usage: fault drop-event <network-up|network-down|mqtt-connected|mqtt-disconnected|all-link|none>");
    return;
  }
  char names[80];
  if(mask == 0u){
    system_fault_drop_disarm_all();
    out("drop-event: all drops disarmed");
    return;
  }
  system_fault_drop_arm(mask);
  armed_names(names, sizeof(names));
  out("drop-event armed: %s (next post of each is dropped once, as if the event queue were full)", names);
  out("expect 'fault: dropped <event>', the poster's 'post failed, supervisor polls the link (ISS-040)', "
      "then the supervisor acting within %lu ms", (unsigned long)SUPERVISOR_TICK_MS);
}

static void cmd_status(void){
  static system_health_snapshot_t h; // this task only; off the 3 KB stack
  system_health_get(&h);
  uint64_t up = uptime_ms();
  const system_health_record_t* r = &h.record;

  if(!h.initialized){
    out("health record not initialised");
  } else {
    out("reset %s (%s%s), note %s%s%s%s, record from %s%s, storage %s",
        system_reset_reason_name(h.resetReason), system_reset_class_name(h.resetClass),
        h.restartRecovered ? ", restart finished by the RTC watchdog" : "",
        h.note.valid ? system_restart_cause_name(h.note.cause) : "-",
        h.note.detail[0] ? " (" : "", h.note.detail, h.note.detail[0] ? ")" : "",
        system_health_source_name(h.recordSource), h.recordReset ? " (started from zero)" : "",
        h.storageOk ? "ok" : esp_err_to_name((esp_err_t)h.storageErr));
    out("boots %lu, crashes %lu, crash streak %u (safe mode at %u, defaults at %u), brownouts %lu",
        (unsigned long)r->bootCount, (unsigned long)r->crashCount, (unsigned)r->crashStreak,
        (unsigned)SYSTEM_SAFE_MODE_CRASH_STREAK, (unsigned)SYSTEM_DEFAULTS_BOOT_CRASH_STREAK,
        (unsigned long)r->brownoutCount);
    if(r->crashCount > 0){
      char what[SYSTEM_HEALTH_REASON_LEN];
      system_health_describe_crash(&r->lastCrash, what, sizeof(what));
      out("last crash: %s, in boot %lu, after %lu s", what,
          (unsigned long)r->lastCrash.bootCount, (unsigned long)r->lastCrash.uptimeSec);
    }
    if(h.safeMode){
      out("safe mode: yes, %s; normal boot retry in %lu s", h.safeModeReason,
          sec_left(SYSTEM_SAFE_MODE_RETRY_MS, up));
      out("built-in defaults: %s (getter %s)", h.configDefaults ? "yes, configuration files ignored" : "no",
          system_health_defaults_boot() ? "true" : "false");
    } else if(h.stableReached){
      out("safe mode: no; stable: yes (after %lu s)", (unsigned long)(SYSTEM_STABLE_UPTIME_MS / 1000u));
    } else {
      out("safe mode: no; stable: no, in %lu s", sec_left(SYSTEM_STABLE_UPTIME_MS, up));
    }
  }

  system_monitor_status_t m;
  system_monitor_get_status(&m);
  out("monitor %s, hwWdtOk %s (timeout %lu s), idle1Watched %s, watchCount %u, stackMinFreeBytes %lu",
      m.started ? "running" : "NOT running", m.hwWdtOk ? "yes" : "no", (unsigned long)m.hwWdtTimeoutS,
      m.idle1Watched ? "yes" : "no", (unsigned)m.watchCount, (unsigned long)m.stackMinFreeBytes);
  for(uint8_t i = 0; i < SYSTEM_WATCH_MAX_ENTRIES; i++){
    system_watch_report_t w;
    if(!system_monitor_entry_at(i, &w)) continue;
    out("  watch %-15s budget %6lu ms, last beat %lu ms ago", w.name, (unsigned long)w.budgetMs,
        ms_ul(w.elapsedMs));
  }
  out("logDropped %lu, uptime %lu s, free heap %lu, console stack min free %lu",
      (unsigned long)logger_dropped_count(), ms_ul(up / 1000u), (unsigned long)esp_get_free_heap_size(),
      (unsigned long)uxTaskGetStackHighWaterMark(NULL));
  char names[80];
  armed_names(names, sizeof(names));
  out("drop-event armed: %s", names);
  out("crash-config armed: %s", system_fault_crash_config_armed() ? "yes" : "no");
}

static void cmd_hang(const char* name){
  if(name == NULL){
    out("usage: fault hang <task>");
    return;
  }
  TaskHandle_t h = (strlen(name) < configMAX_TASK_NAME_LEN) ? xTaskGetHandle(name) : NULL;
  if(h == NULL){
    out("refused: no task named '%s' (names are case-sensitive; 'fault status' lists watched ones)", name);
    return;
  }
  if(h == xTaskGetCurrentTaskHandle()){
    out("refused: '%s' is this console", name);
    return;
  }
  if(strncmp(name, "IDLE", 4) == 0 || strncmp(name, "ipc", 3) == 0){
    out("refused: '%s' is an IDF system task (to starve an idle task use 'fault spin <core>')", name);
    return;
  }

  system_watch_report_t w;
  if(strcmp(name, "monitor") == 0){
    out("suspending monitor: nothing feeds the hardware TWDT, expect a task_wdt reset in about %lu s",
        (unsigned long)SYSTEM_HW_WDT_TIMEOUT_S);
  } else if(system_monitor_find_task(h, &w)){
    out("suspending %s, budget %lu ms (last beat %lu ms ago): expect restart 'health_watchdog (%s)'",
        name, (unsigned long)w.budgetMs, ms_ul(w.elapsedMs), w.name);
  } else {
    out("suspending %s: not watched, no restart expected from it (a task waiting on its lock is "
        "caught by its own budget)", name);
  }
  Serial.flush();
  vTaskSuspend(h);
  out("'%s' suspended", name);
}

static void spin_task(void*){
  for(;;){
    __asm__ __volatile__("nop"); // never blocks, never yields
  }
}

static void cmd_spin(const char* arg){
  if(arg == NULL || (strcmp(arg, "0") != 0 && strcmp(arg, "1") != 0)){
    out("usage: fault spin <0|1>");
    return;
  }
  BaseType_t core = (arg[0] == '0') ? 0 : 1;
  system_monitor_status_t m;
  system_monitor_get_status(&m);
  bool idleWatched = (core == 0) ? m.hwWdtOk : m.idle1Watched;

  out("busy loop on core %d at priority %d: IDLE%d starves, expect a task_wdt reset in about %lu s",
      (int)core, FAULT_SPIN_PRIORITY, (int)core, (unsigned long)SYSTEM_HW_WDT_TIMEOUT_S);
  if(core == 1){
    out("core 1 services stop too: a 'health_watchdog (<service>)' restart may come first");
  } else {
    out("the monitor (priority %d) still runs on core 0, only the IDLE0 subscription can trip",
        SYSTEM_MONITOR_PRIORITY);
  }
  if(!idleWatched){
    out("warning: IDLE%d is not on the hardware watchdog (see 'fault status'): no reset may follow", (int)core);
  }
  Serial.flush();
  if(xTaskCreatePinnedToCore(spin_task, FAULT_SPIN_TASK_NAME, FAULT_SPIN_STACK_BYTES, NULL,
                             FAULT_SPIN_PRIORITY, NULL, core) != pdPASS){
    out("spin task not created (out of memory)");
  }
}

static void cmd_panic(void){
  out("abort() now: expect reset reason panic, a crash (streak +1; %u in a row = safe mode, %u with a crash "
      "in safe mode = defaults)",
      (unsigned)SYSTEM_SAFE_MODE_CRASH_STREAK, (unsigned)SYSTEM_DEFAULTS_BOOT_CRASH_STREAK);
  Serial.flush();
  abort();
}

static void restart_cb(void*){
  system_restart(SYSTEM_RESTART_PLANNED, "fault");
}

static void cmd_restart(void){
  if(gRestartTimer == NULL){
    esp_timer_create_args_t args;
    memset(&args, 0, sizeof(args));
    args.callback = restart_cb;
    args.dispatch_method = ESP_TIMER_TASK;
    args.name = "faultrestart";
    esp_err_t err = esp_timer_create(&args, &gRestartTimer);
    if(err != ESP_OK){
      gRestartTimer = NULL;
      out("restart timer not created: %s", esp_err_to_name(err));
      return;
    }
  }
  out("planned restart in %d ms via system_restart() on the esp_timer task (like the portal): not a crash",
      FAULT_RESTART_DELAY_US / 1000);
  esp_err_t err = esp_timer_start_once(gRestartTimer, FAULT_RESTART_DELAY_US);
  if(err != ESP_OK) out("restart timer not started: %s", esp_err_to_name(err));
}

/* line is modified (tokenised). */
static void handle_line(char* line){
  char* save = NULL;
  const char* word = strtok_r(line, " \t", &save);
  if(word == NULL) return;
  if(strcmp(word, "fault") != 0){
    out("ignored: commands start with 'fault' (try 'fault help')");
    return;
  }
  const char* cmd = strtok_r(NULL, " \t", &save);
  const char* arg = strtok_r(NULL, " \t", &save);
  if(strtok_r(NULL, " \t", &save) != NULL){
    out("refused: too many arguments (try 'fault help')");
    return;
  }

  if(cmd == NULL || strcmp(cmd, "help") == 0){
    if(arg != NULL){ out("refused: 'help' takes no argument"); return; }
    cmd_help();
  } else if(strcmp(cmd, "status") == 0){
    if(arg != NULL){ out("refused: 'status' takes no argument"); return; }
    cmd_status();
  } else if(strcmp(cmd, "hang") == 0){
    cmd_hang(arg);
  } else if(strcmp(cmd, "spin") == 0){
    cmd_spin(arg);
  } else if(strcmp(cmd, "panic") == 0){
    if(arg != NULL){ out("refused: 'panic' takes no argument"); return; }
    cmd_panic();
  } else if(strcmp(cmd, "restart") == 0){
    if(arg != NULL){ out("refused: 'restart' takes no argument"); return; }
    cmd_restart();
  } else if(strcmp(cmd, "drop-event") == 0){
    cmd_drop_event(arg);
  } else if(strcmp(cmd, "crash-config") == 0){
    cmd_crash_config(arg);
  } else {
    out("refused: unknown command '%s' (try 'fault help')", cmd);
  }
}

/* ------------------------------------------------------------ task */

static void console_task(void*){
  char line[FAULT_LINE_LEN];
  size_t len = 0;
  bool overflow = false;

  for(;;){
    int c;
    while((c = Serial.read()) >= 0){
      if(c == '\r' || c == '\n'){
        if(overflow){
          out("ignored: line longer than %u characters", (unsigned)(sizeof(line) - 1u));
        } else if(len > 0){
          line[len] = '\0';
          handle_line(line);
        }
        len = 0;
        overflow = false;
        continue;
      }
      if(overflow || c < 0x20 || c > 0x7E) continue; // control bytes (terminal noise) dropped
      if(len + 1u >= sizeof(line)){
        overflow = true;
        continue;
      }
      line[len++] = (char)c;
    }
    vTaskDelay(pdMS_TO_TICKS(FAULT_POLL_MS));
  }
}

void system_fault_inject_start(void){
  static bool started = false; // setup() only
  if(started) return;
  started = true;

  if(xTaskCreatePinnedToCore(console_task, FAULT_TASK_NAME, FAULT_TASK_STACK_BYTES, NULL,
                             FAULT_TASK_PRIORITY, NULL, FAULT_TASK_CORE) != pdPASS){
    LOG_ERROR(MODULE, "Console task not created: fault injection unavailable");
    return;
  }
  LOG_WARN(MODULE, "FAULT-INJECTION BUILD, not for production: stable after %lu s, safe-mode retry after %lu s; "
           "type 'fault help'",
           (unsigned long)(SYSTEM_STABLE_UPTIME_MS / 1000u), (unsigned long)(SYSTEM_SAFE_MODE_RETRY_MS / 1000u));
}

#endif // GATEWAY_FAULT_INJECTION
