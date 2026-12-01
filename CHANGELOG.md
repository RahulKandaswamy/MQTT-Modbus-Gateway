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
- Saving configuration from the portal can no longer destroy the working configuration: the
  new file is written to `<file>.tmp`, validated, the current file is kept as `<file>.bak`,
  then swapped in, so a power cut, crash or dropped upload leaves the old or the new complete
  file (ISS-002).
- The portal no longer reports "saved" and reboots when a save or tag upload failed; the
  reboot happens only after a successful save and no longer blocks the web server (ISS-002,
  part of ISS-019).
- `SERIAL_8N2`, offered by the portal, is now supported (it silently fell back to 8N1).
- Portal messages are inserted as text, never as HTML (part of ISS-033).

### Added
- `GET /api/system` reports configuration problems (`config`) and boot step failures
  (`boot`); the portal dashboard shows them in a warning banner. Existing fields are unchanged.
- At boot, an unusable `system_config.json` or `tag_config.json` falls back to its last good
  copy (`.bak`) before defaults; `/api/system` reports it as `systemFromBackup` /
  `tagsFromBackup`, and `GET /api/config` returns the loaded copy (ISS-002).
- JSON replies for configuration saves: 400 with the rejection reasons, 409 busy or upload
  expired, 413 too large, 500 storage failure, 503 not enough memory (`Retry-After`) or
  already rebooting (ISS-002).

### Changed
- Tags are validated when loaded. A tag is skipped, with the reason reported, when it has no
  or an invalid `tagId`, a duplicate `tagId`, no or an unknown `dataType`, an empty `topic`,
  a MODBUS source without a `modbus` object, `slaveId` outside 1..247, an invalid `address` or
  `functionCode`, or a `quantity` that does not match the data type. Tag files that loaded
  such tags before will now load fewer tags.
- An omitted `quantity` now defaults from the data type (2 for 32-bit types instead of 1).
- Boot order: the hotspot and portal start before the field services; Wi-Fi station mode
  starts after MQTT is initialised.
- **Configuration saves are strict** (breaking for API clients other than the portal): any
  invalid field, unknown value, skipped tag, missing section, or a missing/empty `wifi.ssid`,
  `mqtt.broker`, `mqtt.port`, `portal.username` or `portal.password` rejects the whole save
  with 400. Before, any JSON was accepted (`{}` too) and any file was accepted as the tag
  list. Boot loading stays tolerant. Under the pre-1.0 rule this calls for a MINOR bump.
- The portal uploads the tag file as the raw request body (`application/json`) instead of
  `multipart/form-data`; the firmware still accepts multipart.

## [0.1.0] - 2026-11-17

Initial import: pinned dependencies, native unit tests, CI, README; core and Nextion
modules removed; placeholder credentials.
