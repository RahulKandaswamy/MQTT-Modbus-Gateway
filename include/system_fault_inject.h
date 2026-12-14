#ifndef SYSTEM_FAULT_INJECT_H
#define SYSTEM_FAULT_INJECT_H

/**
 * @file system_fault_inject.h
 * @brief Serial fault-injection console for the owner's watchdog / safe-mode
 *        hardware tests (ISS-005). Fault-injection build only.
 *
 * Built only with -D GATEWAY_FAULT_INJECTION (platformio.ini
 * env:esp32-s3-relay-1ch-faultinject, which also shortens the stable time to
 * 1 min and the safe-mode retry to 2 min). In every other build
 * system_fault_inject_start() is an empty inline function and
 * src/system_fault_inject.cpp compiles to nothing: the production firmware has
 * no command reader and none of its strings.
 *
 * The console is a task (not watched, priority 1, 3 KB stack, core 1) that
 * reads lines from Serial (USB-CDC) and accepts:
 *   fault help              list the commands
 *   fault status            reset record, safe mode, monitor and watch entries
 *   fault hang <task>       vTaskSuspend() a task by its FreeRTOS name
 *   fault spin <0|1>        busy-loop at priority 6 pinned to that core
 *   fault panic             abort()
 *   fault restart           planned restart through system_restart()
 *   fault drop-event <e>    drop the next post of link event e once, as a full
 *                           event queue would (ISS-040 test); e = network-up,
 *                           network-down, mqtt-connected, mqtt-disconnected,
 *                           all-link, or none to disarm (system_fault_drop.h)
 *   fault crash-config on|off  arm / disarm a panic in the config module just
 *                           before it reads the configuration files (ISS-042,
 *                           ADR 0022 test). Kept in RTC_NOINIT memory: survives
 *                           the crash resets it causes and planned restarts;
 *                           cleared by "off" and by a power cycle
 *                           (system_fault_arm.h)
 * Every command prints one "FAULT: ..." line straight to Serial before it acts.
 * Lines longer than the buffer are ignored.
 */

#ifdef __cplusplus
extern "C" {
#endif

#include <stdbool.h>

#ifdef GATEWAY_FAULT_INJECTION
/* Last line of setup() (normal and safe mode). Starts the console task once;
 * a failure is logged, nothing else changes. */
void system_fault_inject_start(void);

/* ISS-042 hardware test: true if `fault crash-config on` is armed. The config
 * module calls it just before it reads the configuration files (never in a
 * defaults boot, where it does not read them) and panics (abort()) if true,
 * simulating a configuration that crashes the parser. False before the
 * "health record" boot step has run, and at a boot after a power cycle
 * (reset class POWER or BROWNOUT; the arm is cleared then). Any task;
 * intended for setup() ("config init"). */
bool system_fault_crash_config_armed(void);
#else
static inline void system_fault_inject_start(void) {}
/* Normal firmware: never armed (constant, no code, no RTC memory). */
static inline bool system_fault_crash_config_armed(void) { return false; }
#endif

#ifdef __cplusplus
}
#endif

#endif
