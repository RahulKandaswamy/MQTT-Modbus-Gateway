# 0012. Software watchdog per task, reset record and crash-loop safe mode

- **Status:** Accepted
- **Date:** 2026-12-05
- **Related:** ISS-005, ISS-041, ADR 0007, ADR 0010, ADR 0011

## Context

The gateway only had the framework defaults: panic → reboot, the interrupt watchdog, and the
task watchdog (TWDT, 5 s) on IDLE0 only. A task that hangs without spinning (a lock that is
never released, a library call that never returns) was never detected, so the device looked
alive while it sent no data. Core 1, where the services run, was not watched at all: Arduino's
`loopTask` busy-looped there and starved IDLE1. The reset reason was never read, and a crash
loop restarted forever, with the portal barely reachable.

The ESP32-S3 has one TWDT (one hardware timer, one timeout shared by every subscribed task); the
other hardware watchdogs are used by the interrupt watchdog and the bootloader. Options for
watching tasks: (A1) subscribe every service task to the TWDT, which forces one timeout on
all of them (≥ 60 s for the supervisor), means feeding inside every long wait and does not say
which task hung; (A2) a software watchdog per task inside one monitor task, with only the
monitor on the TWDT. Options for leaving safe mode: (B1) by hand only; (B2) automatic retry
plus a portal button.

## Decision

A2 and B2 (owner, 2026-12-05).

- **Software watchdog per task.** A monitor task (core 0, priority 10, 1 s tick) keeps a
  12-entry registry: name, budget, last beat. An entry that misses its budget restarts the
  gateway through `system_restart(HEALTH_WATCHDOG, <task>)`. Only the monitor, IDLE0 and IDLE1
  are on the TWDT, which is set to 10 s with panic; IDLE1 is subscribed after `setup()`, when
  `loop()` deletes the Arduino loop task. Boot is watched as one entry (60 s per step).
- **Integrated in `system_task`.** `system_task_set_watch(&t, budget)` (minimum 3 s); a task
  is beaten only by its own `should_run()`, `system_task_wait()` (1 s slices) and
  `system_task_beat()`; `system_task_stop()` beats the calling controller between slices.
  Budgets cover the longest legitimate gap between beats with a wide margin and are tied to
  the waits they cover by `static_assert`s: supervisor 15 s, mqtt 90 s, subscriber 30 s, Wi-Fi
  15 s, publisher, acquisition and dispatcher 10 s. Locks that a hung holder could keep
  (logger 100 ms, tag runtime and Modbus 1 s) are bounded, so the waiting task is not blamed.
- **Reset record.** Every boot classifies the previous reset from `esp_reset_reason()` and a
  restart note in `RTC_NOINIT` memory (magic + CRC) that `system_restart()`, the single path
  for firmware-initiated restarts, writes first: crash (panic, any watchdog, our watchdog or
  out-of-memory restart), planned, power, brownout, other. Counters, crash streak and last
  crash live in NVS (namespace `health`, versioned blob) with an RTC mirror. NVS is written only
  when something important changes, at most once per 16 boots in any boot loop; a transient
  NVS read error never overwrites the stored record. `system_restart()` arms the RTC watchdog
  (5 s, system reset) so a restart that hangs in a shutdown handler still resets. If two
  restarts overlap, the first note stays unless the later cause is a crash and the first is
  not, so a watchdog restart is never recorded as planned.
- **Safe mode.** A crash reset with a crash streak ≥ 3 boots only the recovery steps (hotspot,
  Wi-Fi station, portal, monitor); field services and the supervisor are not started. Any
  non-crash reset (power-on, reset button, portal save, the portal "Restart normally" button,
  the automatic retry after 60 min) gives one normal attempt with the streak unchanged, so a
  crash before the next stable point goes straight back to safe mode. A normal boot that runs
  10 min is stable and clears the streak. There is no separate "exit" flag.
- `/api/system` reports the reset record, safe mode and the watchdog status;
  `POST /api/system/normal-boot` restarts normally from safe mode.

## Consequences

- A hung service task restarts the gateway within its budget and the portal says which task;
  a spinning task on either core and a hung monitor are caught by the TWDT (no task name).
- Crash loops in the field services stop after 3 crashes with the portal reachable; a
  temporary cause clears itself through the hourly retry.
- Safe mode cannot stop a crash loop inside a recovery step (config load, web server, Wi-Fi):
  those steps still run (recorded as an issue).
- Library tasks (httpd, esp-mqtt, eModbus, the Arduino event task) are not watched: a task
  blocked on a socket or lock does not starve an idle task (recorded as an issue).
- After a power loss the counters can lag by up to 15 boots (NVS written less often); the
  crash streak up to 3 is always persisted.
- A new watched task needs one `system_task_set_watch()` call and a justified budget
  (firmware-conventions §2). Firmware restarts go through `system_restart()` only.
- Hardware tests use a separate build (`esp32-s3-relay-1ch-faultinject`) with a serial fault
  console and shortened times (stable 1 min, retry 2 min); production refuses those times.
- When OTA exists (Q-005), the stable point is where the new image should be marked valid
  (`verifyRollbackLater()`); today the Arduino core marks it valid at boot.
