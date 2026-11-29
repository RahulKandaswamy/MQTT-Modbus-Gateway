# Changelog

All notable changes to the gateway firmware, web portal and LittleFS image.
Format: [Keep a Changelog](https://keepachangelog.com/en/1.1.0/); versions follow
`docs/VERSIONING.md`.

## [Unreleased]

### Fixed
- The gateway no longer stops at boot when `system_config.json` or `tag_config.json` is
  missing, empty, corrupt, too large or invalid: it falls back to built-in defaults (or 0 tags)
  and always brings up the setup hotspot and portal (ISS-001).
- A field service that fails to start (Modbus, dispatcher, acquisition, publisher,
  subscriber, MQTT) no longer stops boot; services that depend on it are not started.
  Out-of-memory in such a service no longer restarts the device (ISS-001).
- Out-of-range config numbers are rejected instead of wrapping (e.g. MQTT port 70000 used to
  become 4464); over-long strings fall back to the default instead of being truncated.

### Added
- `GET /api/system` reports configuration problems (`config`) and boot step failures
  (`boot`); the portal dashboard shows them in a warning banner. Existing fields are unchanged.

### Changed
- Tags are validated when loaded. A tag is skipped, with the reason reported, when it has no
  or an invalid `tagId`, a duplicate `tagId`, no or an unknown `dataType`, an empty `topic`,
  a MODBUS source without a `modbus` object, `slaveId` outside 1..247, an invalid `address` or
  `functionCode`, or a `quantity` that does not match the data type. Tag files that loaded
  such tags before will now load fewer tags.
- An omitted `quantity` now defaults from the data type (2 for 32-bit types instead of 1).
- Boot order: the hotspot and portal start before the field services; Wi-Fi station mode
  starts after MQTT is initialised.

## [0.1.0] - 2026-11-17

Initial import: pinned dependencies, native unit tests, CI, README; core and Nextion
modules removed; placeholder credentials.
