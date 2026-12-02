# 0007. Fail-safe boot: recovery path first, field services may fail

- **Status:** Accepted
- **Date:** 2026-12-02 (recorded; implemented for ISS-001 on 2026-11-29)
- **Related:** ISS-001, ISS-005, ISS-029, ADR 0004

## Context

`setup()` used to initialise every module in one chain and return at the first failure, with
Wi-Fi and the web server last. A bad config file, or any field service failing, left the
device without hotspot and portal: recovery needed USB.

## Decision

- Boot is one ordered step table (`src/system_boot_table.cpp`, data only, host-tested) run
  by a host-tested runner (`src/system_boot.cpp`). Every step runs; a failure never stops
  later steps; failures and skips are recorded (`system_get_boot_status()`).
- Two groups: RECOVERY (logger, config, events, Wi-Fi hotspot, web portal, Wi-Fi station
  start) and FIELD (tag runtime, Modbus, dispatcher, acquisition, publisher, subscriber,
  MQTT). A step that depends on a failed or skipped step is skipped.
- Order: the hotspot (`wifi init`) and portal (`web server start`) come up before any FIELD
  step; Wi-Fi station start runs after `mqtt init`, so the one-time NETWORK_UP event always
  finds MQTT initialised (a review caught this race).
- Only out-of-memory in a RECOVERY step restarts the device; FIELD out-of-memory is recorded.
- `config_init()` never fails: bad files and fields fall back to defaults / skipped tags and
  are reported as faults (`config_get_status()`).
- Config and boot faults are visible in `/api/system` (`config`, `boot`) and on the
  dashboard banner.

## Consequences

- The device is always reachable without USB unless a RECOVERY step itself fails or the
  firmware crashes; boot-loop protection and a safe mode are still open (ISS-005).
- New services are added as rows in the boot table with a group and dependencies; the table
  tests check the order rules.
