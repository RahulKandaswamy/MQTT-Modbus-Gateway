#ifndef SYSTEM_HEALTH_H
#define SYSTEM_HEALTH_H

/**
 * @file system_health.h
 * @brief Boot record, reset reason, safe mode and the single restart path
 *        (ISS-005, target glue for system_health_record.h).
 *
 * Storage:
 *  - Restart-cause note: RTC_NOINIT memory, magic + CRC-32. Written by
 *    system_restart() right before esp_restart(), and as an uptime breadcrumb
 *    (cause NONE) by system_health_tick(). Read and cleared once at boot.
 *  - Record (counters, crash streak, last crash): NVS namespace "health", key
 *    "record", one blob (version + CRC), plus an RTC_NOINIT mirror with the same
 *    layout. The mirror is written first, so a crash loop is still detected
 *    when NVS cannot be read or written (storageOk false). Storage problems
 *    never block boot and never restart the device.
 *  - Writes: the RTC mirror once at boot (system_health_boot) and once when a
 *    normal boot becomes stable if the crash streak was non-zero. NVS only
 *    when system_health_nvs_write_needed() says so (first record, a change of
 *    the crash streak up to the defaults-boot threshold 5 (ADR 0022), a
 *    change of the record's defaultsBoot flag, the stable clear, or 16
 *    boots behind), so a boot loop cannot wear the nvs partition, and never in
 *    a boot whose NVS read failed with an unexpected error (a transient error
 *    must not replace a good record with a fresh one). Nothing else.
 *
 * Threads: system_health_boot() runs in setup() before any other task of
 * ours. Afterwards the record, stableReached and storageOk change only in
 * system_health_tick(), which only the health monitor task (ISS-005 step 2)
 * calls. Every read and write of the snapshot and the note is under one
 * spinlock (critical section of a few hundred bytes of copying); the RTC
 * mirror and NVS are only touched by those two single writers.
 */

#include <stdbool.h>
#include <stdint.h>

#include "system_err.h"
#include "system_health_record.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
  bool initialized;                      /* system_health_boot() has run */
  system_reset_reason_t resetReason;     /* this boot's reset reason */
  system_reset_class_t resetClass;
  bool restartRecovered;                 /* ISS-047: the previous reset was a planned
                                            restart (planned note) finished by an RTC
                                            watchdog (reason wdt); class PLANNED */
  system_health_note_info_t note;        /* restart-cause note read at this boot */
  system_health_record_t record;         /* as stored after this boot's update */
  system_health_source_t recordSource;   /* where the previous record came from */
  bool recordReset;                      /* no valid record (first boot, erased,
                                            corrupt or other version): counters restarted */
  bool storageOk;                        /* NVS read and every NVS write succeeded */
  int32_t storageErr;                    /* esp_err_t of the last NVS failure, 0 = none */
  bool safeMode;                         /* field services not started this boot */
  bool configDefaults;                   /* ADR 0022: safe mode on built-in defaults,
                                            configuration files not read (implies
                                            safeMode); reason: system_health_defaults_reason
                                            (record.crashStreak) */
  bool streakLowered;                    /* ADR 0022: non-crash reset after a defaults
                                            boot, crash streak lowered to 3 */
  char safeModeReason[SYSTEM_HEALTH_REASON_LEN]; /* "" when not in safe mode */
  bool stableReached;                    /* normal boot ran SYSTEM_STABLE_UPTIME_MS */
} system_health_snapshot_t;

/* The "health record" boot step (RECOVERY): reads and clears the note, loads
 * the record (NVS, else RTC mirror, else fresh), counts this boot, decides
 * safe mode, stores the record (mirror, then NVS). Always SYS_OK: storage
 * problems are reported through storageOk / storageErr. setup() only; a second
 * call is a no-op. Does not log (the logger may have failed); main.cpp logs
 * the outcome from the snapshot. */
sys_status_t system_health_boot(void);

/* Copies the current state into *out (all zero / initialized false before
 * system_health_boot()). Any task; not from an ISR. No-op if out is NULL. */
void system_health_get(system_health_snapshot_t* out);

/* True if this boot is in safe mode (decided by system_health_boot()). Any
 * task. Used as main.cpp's field gate. */
bool system_health_safe_mode(void);

/* ADR 0022 / ISS-042: true if this boot runs on built-in defaults (crash
 * streak >= SYSTEM_DEFAULTS_BOOT_CRASH_STREAK after a crash reset): the
 * configuration files must not be read or parsed at all. Valid once the
 * "health record" boot step has run, which the boot table runs before
 * "config init" (static_assert in system_boot_table.cpp); false before it.
 * Never changes afterwards in this boot. Any task, never blocks, not from an
 * ISR. Implemented in src/system_health_mode.cpp (host-tested). */
bool system_health_defaults_boot(void);

/* Publishes this boot's mode for system_health_defaults_boot(). Called once
 * by system_health_boot() (setup(), "health record" step) only; a later call
 * is ignored, so the mode cannot change within a boot. */
void system_health_mode_publish(bool configDefaults);

/* Called by the health monitor (ISS-005 step 2) every second with the uptime
 * since boot. Does nothing before system_health_boot() has run (the previous
 * boot's note must be read first). Writes the uptime breadcrumb (not after
 * system_restart() wrote its note); in a normal boot, once uptime
 * reaches SYSTEM_STABLE_UPTIME_MS, marks it stable (crash streak 0; if it was
 * non-zero: RTC mirror, and NVS unless its read failed at boot; a failed NVS
 * write is not retried this boot); in safe mode, once SYSTEM_SAFE_MODE_RETRY_MS is
 * reached, restarts with SYSTEM_RESTART_SAFE_MODE_RETRY (does not return).
 * One task only (the monitor); not from an ISR. Nothing calls it yet. */
void system_health_tick(uint64_t uptimeMs);

/* The one path for every restart the firmware initiates. Writes the note
 * (cause, uptime, detail truncated to SYSTEM_HEALTH_DETAIL_LEN - 1 chars, may
 * be NULL), arms the RTC watchdog as a hardware fallback (5 s, system reset
 * that keeps RTC memory), prints one line straight to Serial (not through the
 * logger: a hung task may hold the logger mutex forever; formatted on the
 * stack, no heap), flushes Serial (bounded by the USB-CDC TX timeout, about
 * 100 ms), switches the flash/PSRAM bus (MSPI) to low speed, then
 * esp_restart(). It never sleeps otherwise: a caller that wants a pause for
 * the console (setup() only) waits before calling it.
 * Low-speed switch (ISS-047): esp_restart() in this framework (ESP-IDF 4.4.7)
 * ends in a CPU-only reset that keeps the tuned high-speed MSPI timing, and
 * the ROM then often fails to load the bootloader ("Checksum failure",
 * ets_main.c 329). IDF's flash-boot RTC watchdog recovers, but the next boot
 * sees ESP_RST_WDT and would count a planned restart as a crash.
 * spi_timing_change_speed_mode_cache_safe(true) removes the tuning first, so
 * the ROM reads the bootloader correctly and the next boot sees ESP_RST_SW.
 * The reset stays a CPU reset: a digital system reset would also reset the
 * USB-Serial-JTAG and lose the host's USB console.
 * esp_restart()'s shutdown handlers still run (here esp_wifi_stop), now with
 * flash and PSRAM at 20 MHz: slower, bounded by the RTC watchdog fallback.
 * If esp_restart() hangs in a shutdown handler (e.g. esp_wifi_stop while a
 * task is wedged in Wi-Fi/lwIP), the RTC watchdog resets the chip, and if the
 * ROM boot still fails now and then (1 in 10 restarts in the hardware test
 * after the low-speed switch), IDF's flash-boot RTC watchdog resets it: either
 * way the next boot sees ESP_RST_WDT. With this function's note that is
 * classified by the note (system_health_classify, ISS-047): PLANNED,
 * SAFE_MODE_RETRY and USER_NORMAL_BOOT stay planned, flagged as
 * restartRecovered in the snapshot (no crash counted, crash streak and last
 * crash unchanged); HEALTH_WATCHDOG and BOOT_OOM stay crashes.
 * Not covered: the IDF panic handler and the hardware TWDT panic call
 * esp_restart_noos() directly, without the low-speed switch (not ours to
 * change). If that ROM boot fails, the flash-boot RTC watchdog recovers and
 * the reason becomes ESP_RST_WDT instead of PANIC / TASK_WDT: still a crash
 * (note NONE or a crash note), only the exact reason is lost. One case is
 * lost: a panic inside a planned restart (e.g. in a shutdown handler), with
 * the planned note already written, whose ROM boot then fails, reads as a
 * recovered planned restart. That takes two faults in one restart, and the
 * flag still shows it.
 * Concurrent calls (e.g. the monitor's HEALTH_WATCHDOG while the web reboot
 * timer's PLANNED restart runs): the first caller restarts; a later caller only
 * replaces the note if its cause is a crash and the noted one is not
 * (system_health_restart_note_replace: a crash is never recorded as planned),
 * prints one line, and then blocks forever without arming the RTC watchdog
 * again or running the shutdown handlers a second time.
 * Allowed from any task, including the esp_timer task (web reboot timer) and
 * event handlers, since it never returns. NOT from an ISR (esp_restart runs
 * shutdown handlers and suspends the scheduler) and not from inside a
 * critical section. */
void system_restart(system_restart_cause_t cause, const char* detail) __attribute__((noreturn));

#ifdef __cplusplus
}
#endif

#endif
