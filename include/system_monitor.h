#ifndef SYSTEM_MONITOR_H
#define SYSTEM_MONITOR_H

/**
 * @file system_monitor.h
 * @brief Health monitor: one software watchdog per task, and the only task on
 *        the hardware task watchdog besides the idle tasks (ISS-005, design A2).
 *
 * Registry: a static system_watch table (system_watch.h) under a spinlock.
 * The functions below may be called from any task (not from an ISR, not inside
 * a critical section), also before system_monitor_start(): entries made then
 * are checked once the monitor runs. A beat is a few hundred ns (clock read,
 * spinlock, at most SYSTEM_WATCH_MAX_ENTRIES compares).
 *
 * Monitor task (system_monitor_start, the "monitor start" boot step, RECOVERY,
 * runs in safe mode too): static 4 KB stack, priority SYSTEM_MONITOR_PRIORITY,
 * pinned to core 0 (services run on core 1). Every SYSTEM_MONITOR_PERIOD_MS:
 *  1. feeds the hardware task watchdog (it is subscribed),
 *  2. calls system_health_tick(uptime): stable after 10 min, safe-mode retry
 *     after 60 min,
 *  3. if an entry is overdue, prints one line straight to Serial and calls
 *     system_restart(SYSTEM_RESTART_HEALTH_WATCHDOG, name) (counted as a crash),
 *  4. logs a WARN once per stall for every entry past half its budget (the
 *     logger gives up after LOGGER_LOCK_TIMEOUT_MS, so this never blocks).
 *
 * Hardware task watchdog (TWDT): reconfigured to SYSTEM_HW_WDT_TIMEOUT_S with
 * panic; subscribed: the monitor task and IDLE0 (already subscribed by IDF;
 * checked) at "monitor start", IDLE1 only after setup() through
 * system_monitor_watch_idle1(), called by loop() right before it deletes the
 * Arduino loopTask. During setup() loopTask (priority 1, core 1) runs every
 * boot step, and a CPU-bound step (large tag parse, slow mount) could starve
 * IDLE1 for longer than the TWDT timeout; boot hangs are covered by the "boot"
 * software entry instead. After setup() loopTask is gone, so IDLE1 runs. The
 * TWDT catches what the software watchdog cannot: the monitor itself hanging
 * or starved, and a task busy-looping without blocking on either core.
 *
 * Budgets: the monitor accepts SYSTEM_WATCH_MIN_BUDGET_MS (3 s) ..
 * SYSTEM_WATCH_MAX_BUDGET_MS; shorter ones could trip between a 1 s wait
 * slice and a 1 s monitor period.
 *
 * Owner entries: system_monitor_watch_self() registers the calling task (owner
 * = its FreeRTOS handle). system_monitor_beat_self() beats the calling task's
 * entries; a task without an entry beats nothing (so a call from a library
 * task is harmless). An owner entry must be removed with
 * system_monitor_unwatch_self() by that task before it is deleted (the
 * system_task helper does this in system_task_exit()), so a recycled task
 * handle can never beat it.
 */

#include <stdbool.h>
#include <stdint.h>

#include "system_err.h"
#include "system_watch.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SYSTEM_MONITOR_PERIOD_MS 1000u
/* Hardware TWDT timeout. 10 s: 10 monitor periods, so one slow NVS write or a
 * burst of higher-priority Wi-Fi/lwIP work on core 0 never trips it. */
#define SYSTEM_HW_WDT_TIMEOUT_S 10u
/* Above every service (5), below the IDF system tasks on core 0 (lwIP 18,
 * event loop 20, esp_timer 22, Wi-Fi 23). */
#define SYSTEM_MONITOR_PRIORITY 10
#define SYSTEM_MONITOR_CORE 0
/* system_health_tick() may write NVS and log; system_restart() runs
 * esp_restart()'s shutdown handlers (esp_wifi_stop) on this stack. */
#define SYSTEM_MONITOR_STACK_BYTES 4096u

typedef struct {
  bool started;           /* monitor task running */
  bool hwWdtOk;           /* TWDT reconfigured, monitor and IDLE0 subscribed */
  uint32_t hwWdtTimeoutS; /* SYSTEM_HW_WDT_TIMEOUT_S if the reconfigure worked, else 0 */
  bool idle1Watched;      /* IDLE1 subscribed (after setup(), system_monitor_watch_idle1) */
  uint8_t watchCount;     /* active software watchdog entries */
  uint32_t stackMinFreeBytes; /* monitor task stack high-water mark (minimum free
                                 bytes so far), updated every period; 0 before
                                 the first period */
} system_monitor_status_t;

/* Boot step "monitor start" (setup() only, once). Reconfigures the TWDT,
 * creates the monitor task (static) and subscribes it; checks that IDLE0 is
 * subscribed. SYS_OK whenever the monitor task runs: a partial hardware
 * watchdog setup is logged as one WARN and reported as hwWdtOk = false (the
 * software watchdog works; the TWDT keeps its previous setup), it is not a
 * boot fault. SYS_ERR_FAIL: the task could not be created.
 * SYS_ERR_INVALID_STATE: already called. Never restarts the device. */
sys_status_t system_monitor_start(void);

/* Subscribe core 1's idle task to the TWDT. Call once, after setup(), from
 * loop() right before the Arduino loopTask deletes itself (not earlier: see
 * above). SYS_OK also if it was already subscribed; SYS_ERR_FAIL otherwise
 * (logged, idle1Watched stays false). */
sys_status_t system_monitor_watch_idle1(void);

/* Watch an entry without owner (e.g. the boot sequence). name is copied.
 * SYS_ERR_INVALID_PARAM: name NULL/empty, id NULL, or budget outside
 * [SYSTEM_WATCH_MIN_BUDGET_MS, SYSTEM_WATCH_MAX_BUDGET_MS].
 * SYS_ERR_NO_MEMORY: table full. */
sys_status_t system_monitor_watch(const char* name, uint32_t budgetMs, system_watch_id_t* id);
/* SYS_ERR_NOT_FOUND for a stale or unknown id. */
sys_status_t system_monitor_beat(system_watch_id_t id);
sys_status_t system_monitor_unwatch(system_watch_id_t id);

/* Watch the calling task (owner = its handle). Errors as system_monitor_watch(). */
sys_status_t system_monitor_watch_self(const char* name, uint32_t budgetMs);
/* Beat every entry of the calling task; no-op if it has none. */
void system_monitor_beat_self(void);
/* Remove every entry of the calling task; no-op if it has none. */
void system_monitor_unwatch_self(void);

/* Snapshot for diagnostics (/api/system). No-op if out is NULL. */
void system_monitor_get_status(system_monitor_status_t* out);

/* Diagnostics (fault-injection console). Any task; change nothing.
 * find_task: true if the task with this handle (owner) has an entry; *out gets
 * it (elapsed = time since its last beat). entry_at: true if registry slot
 * 0 .. SYSTEM_WATCH_MAX_ENTRIES - 1 is in use. out may be NULL. */
bool system_monitor_find_task(const void* owner, system_watch_report_t* out);
bool system_monitor_entry_at(uint8_t slot, system_watch_report_t* out);

#ifdef __cplusplus
}
#endif

#endif
