# 0008. Configuration persistence: atomic saves, strict save, tolerant load

- **Status:** Accepted
- **Date:** 2026-12-02 (recorded; implemented for ISS-002 and ISS-029)
- **Related:** ISS-002, ISS-029, ISS-017, ISS-030, ISS-034, ADR 0004, ADR 0006, ADR 0007

## Context

Saving from the portal overwrote the live file in place and accepted any JSON, so a power
cut, a dropped upload or bad content lost the working configuration. A corrupt filesystem was
formatted silently.

## Decision

- **One store, one sequence** (`src/config_store.cpp`, through an injected file-ops table,
  host-tested with a fake filesystem that can cut power after any operation): write
  `<file>.tmp` → read back and validate → remove old `.bak` → rename current → `.bak` (only
  if the current file is usable) → rename `.tmp` → current. Correct even if rename does not
  overwrite. A power cut at any point boots the complete old or the complete new file.
- **Boot load order:** delete a leftover `.tmp`; load the main file; if it is unusable as a
  whole, load `.bak`; else defaults / 0 tags.
- **Strict save, tolerant load:** a save is rejected (HTTP 400 with reasons, nothing changed)
  on any fault, a missing section, or a missing/empty `wifi.ssid`, `mqtt.broker`,
  `portal.username`, `portal.password` or missing `mqtt.port`. Boot loading keeps
  per-field defaults and skips bad tags.
- **Out of memory is never "bad content":** only a real allocation failure counts as
  out of memory (reply 503, nothing changed); ArduinoJson's content limits are a rejection.
- **One writer at a time:** a lock with upload ids; an upload idle for 30 s is reclaimed.
  The portal sends tag files as a raw body (the multipart path cannot detect a disconnect,
  ISS-034).
- **Saves run synchronously in the httpd handler** (bounded 16 KB / 256 KB, single
  client); the reboot after a successful save is scheduled with an esp_timer.
- **Filesystem mount:** probe instead of `begin(true)`; retry once after 100 ms; format only
  an unreadable or blank partition, never on other errors; report `fsFormatted`.
- **Passwords:** an empty password is rejected on save; "empty = keep the current password"
  is deferred to ISS-017 together with masking them in `GET /api/config`.

## Consequences

- API clients other than the portal must send complete, valid configuration (breaking
  change, next release 0.2.0).
- New config fields need a boot default, possibly a save-time "required" check, a fault text
  with an outcome suffix the store strips, `config_system_to_json` support and tests
  (`config-schema-change` skill).
- `GET /api/config` returns the running configuration, not the stored file.
