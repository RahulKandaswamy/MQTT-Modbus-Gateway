# 0004. Configuration as JSON files on LittleFS

- **Status:** Accepted (pre-existing design, recorded 2026-11-29)
- **Date:** 2026-11-29
- **Related:** ISS-001, ISS-002, ISS-003, FEAT-007, Q-002

## Context

Earlier versions had hardcoded configuration. The gateway must be configurable in the field
(portal upload, later remote) without rebuilding firmware.

## Decision

System settings live in `/system_config.json` and the tag list in `/tag_config.json` on
LittleFS, parsed at boot by `config_service` with ArduinoJson. The portal reads and writes
them through the REST API. Defaults ship in `data/`.

## Consequences

- OTA firmware updates keep the configuration; `uploadfs` replaces it.
- Firmware must tolerate configs written by older versions and broken files: safe defaults
  (ISS-001), atomic writes (ISS-002), validation (ISS-003), `configVersion` + migration
  (FEAT-007).
- Schema changes are public-interface changes (`config-schema-change` skill).
