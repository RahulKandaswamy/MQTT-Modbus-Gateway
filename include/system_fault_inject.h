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
 * Every command prints one "FAULT: ..." line straight to Serial before it acts.
 * Lines longer than the buffer are ignored.
 */

#ifdef __cplusplus
extern "C" {
#endif

#ifdef GATEWAY_FAULT_INJECTION
/* Last line of setup() (normal and safe mode). Starts the console task once;
 * a failure is logged, nothing else changes. */
void system_fault_inject_start(void);
#else
static inline void system_fault_inject_start(void) {}
#endif

#ifdef __cplusplus
}
#endif

#endif
