# 0013. Restarts switch the flash interface to low speed; a watchdog-finished planned restart is planned

- **Status:** Accepted
- **Date:** 2026-12-05
- **Related:** ISS-047, ISS-005, ADR 0012 (amends its restart path and reset classification)

## Context

The owner's hardware test of ISS-005 (ESP32-S3R8, 16 MB QIO flash, octal PSRAM, 80 MHz,
Arduino-ESP32 2.0.17 = ESP-IDF 4.4.7) showed that restarts through `system_restart()` often
failed in the ROM: `rst:0xc (RTC_SW_CPU_RST)` followed by `Checksum failure ... ets_main.c 329`
(3 of 5 restarts). IDF's flash-boot RTC watchdog then reset the chip, so the next boot saw
`ESP_RST_WDT`. ADR 0012 classifies every watchdog reset as a crash, so a planned reboot (portal
save, Reboot button, safe-mode retry) counted toward safe mode: three in a row would have put a
healthy gateway in safe mode.

Cause: in this IDF version `esp_restart()` switches the CPU clock to XTAL and does a CPU-only
reset without first taking the MSPI (flash/PSRAM interface) out of its tuned high-speed timing,
which `esp_private/spi_flash_os.h` says is required before such a clock switch. The ROM then
reads the bootloader with the wrong delays.

Options tried on the board:
- A digital system reset (`esp_restart_noos_dig()`): the ROM booted cleanly, but the reset also
  reset the USB-Serial-JTAG unit and the Windows serial console stopped working until a replug.
  ESP-IDF uses a CPU-only reset on this chip for exactly that reason. Rejected.
- Switching the MSPI to low speed (`spi_timing_change_speed_mode_cache_safe(true)`) right before
  `esp_restart()`: USB console kept; 10 of 10 and 9 of 10 restarts clean (one still finished
  through the watchdog).

## Decision

- `system_restart()` switches the MSPI to low speed, then calls `esp_restart()` (CPU reset,
  shutdown handlers run). The panic and task-watchdog paths of IDF are unchanged.
- A reset with reason `wdt` and a valid planned restart note (`planned`, `safe_mode_retry`,
  `user_normal_boot`) is classified **planned** and flagged `restartRecovered`: the note proves
  the firmware started that restart, and the watchdog only finished it. `wdt` with a
  `health_watchdog` or `boot_oom` note, the breadcrumb or no note, and `panic`, `int_wdt`,
  `task_wdt` with any note stay crashes.

## Consequences

- Planned restarts no longer count as crashes, whether or not the ROM boot succeeds.
- A panic inside a planned restart (in a shutdown handler) followed by a failed ROM boot reads
  as a recovered planned restart; it needs two faults in one restart and stays visible through
  the flag.
- Shutdown handlers (only `esp_wifi_stop`) run with the flash at low speed: slower, bounded by
  the 5 s RTC-watchdog fallback.
- The `spi_timing_change_speed_mode_cache_safe` declaration is local (the IDF header does not
  compile as C++): recheck it on any framework upgrade, and re-test restarts on the board.
- A panic restart may still hit the ROM failure; it is then recorded as `wdt` instead of
  `panic`, still a crash.
