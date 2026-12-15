# Changelog

All notable changes to the gateway firmware, web portal and LittleFS image.
Format: [Keep a Changelog](https://keepachangelog.com/en/1.1.0/); versions follow
`docs/VERSIONING.md`.

## [Unreleased]

> **Upgrade note:** the web portal is now part of the firmware (ADR 0006). Flash firmware and
> LittleFS image from the same release; an older firmware with this `littlefs.bin` has no
> portal page. After upgrading, the old `/index.html` on LittleFS is deleted automatically.

> **Upgrade note (MQTT commands, ADR 0019):** retained commands are now ignored unless the tag
> sets `"acceptRetained": true`, and commands sent while a gateway was offline are no longer
> applied when it reconnects (the connection is always a clean session; `mqtt.cleanSession` is
> ignored). Command values outside the tag's type or range are rejected instead of wrapped. A
> sender that relied on any of this must resend or opt in. Tag files with a `tagId` above
> 2147483647 or with two tags on the same `topic` are now refused on save and those tags are
> skipped at boot.

> **Upgrade note (setup hotspot, ADR 0020):** the hotspot is now `Xpredict_Gateway_XXXX` with a
> password per unit (printed on USB serial at boot; `scripts/hotspot_password.py <MAC>`).
> Building firmware needs `secrets/hotspot_key.txt` (`scripts/new_hotspot_key.py`); keep the
> same key for all builds and back it up.

### Fixed
- A configuration that crashes a boot step that also runs in safe mode (e.g. the config
  parser) no longer loops forever: after repeated crashes in safe mode (5 in a row) the
  gateway boots on built-in defaults without reading the files (hotspot only, recovery login,
  never formats), the portal says so and a save repairs it; the file that was in use is kept as
  `<file>.crashed` (ISS-042, ADR 0022).
- Every unit had the same setup hotspot (`Xpredict_Gateway` / `ChangeMe123`), always on: one
  leaked password opened every site. Name and password are now per unit, derived from the
  factory MAC and a build key that is not in git (ISS-020, ADR 0020).
- The Wi-Fi driver stored the hotspot and site Wi-Fi passwords in flash on every boot
  (`WiFi.persistent(false)` came too late); units flashed earlier still hold them (ISS-052).
- MQTT write commands are safe (ISS-013, ISS-014, ADR 0019): `retain` and `qos` were read in
  the wrong order; retained commands are ignored unless the tag sets `acceptRetained`;
  commands queued by the broker while offline are never applied; every value is checked
  against the tag type and range (70000 into a UINT16 used to become 4464, `"abc"` became 0,
  5.5 was cut to 5); cut, oversize or ambiguous payloads (duplicate `"value"` keys) are
  rejected; each rejection logs one WARN with the tag, the reason and the topic.
- A write the slave refuses or that times out no longer marks the tag invalid: write results
  are logged ("Write to <tag> confirmed / failed") and never change the read value (ISS-009
  part, ADR 0021).
- A tag with a `tagId` above 65535 never received its Modbus replies (16-bit lookup).
- Two tags on the same topic: only the first command tag was ever written, or a command tag
  received telemetry. Duplicate topics are now rejected, and so are topics over 127 bytes or
  with MQTT wildcards `+`/`#`, which loaded but never received a command (part of ISS-003).
- A filesystem that cannot be mounted is no longer formatted silently: the gateway retries
  once, formats only an unreadable (corrupt) or blank partition, never on other errors, and
  reports it (`config.fsFormatted`, fault "LittleFS unreadable, formatted (config lost)" or
  "LittleFS empty, formatted (first boot)") (ISS-029).
- The portal page can no longer be lost to a filesystem problem: it is served from the
  firmware (ISS-029).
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
- A client that closes the connection, stalls or sends very slowly during a request (browser
  closed mid-save, phone out of hotspot range) can no longer freeze the portal and API until
  a reboot; a login refusal (401) with a request body now closes the connection instead of
  waiting for the body (ISS-034).
- A Wi-Fi or broker flap no longer leaves duplicate service tasks running (duplicate
  telemetry, or an old MQTT task disconnecting the new session): every service stop now waits,
  bounded, until its task has exited, and a start is refused while an old task is alive
  (ISS-006, ADR 0010).
- Starting and stopping services no longer blocks the system event loop: a supervisor task
  does it, retries a stop that timed out, and renews MQTT subscriptions after a broker
  reconnect (ISS-006, ADR 0011).
- Stopping MQTT can no longer hang forever waiting for a disconnect event; MQTT commands
  queued before a disconnect are no longer written to actuators after a reconnect (ISS-006).
- Wi-Fi state values no longer clash with the dispatcher's in logs (ISS-022).
- A service task that hangs (a lock that is never released, a library call that never
  returns) no longer leaves the gateway looking alive without sending data: every service
  task has its own software watchdog and the gateway restarts, naming the task. Core 1 is now
  watched by the hardware task watchdog too (ISS-005, ADR 0012).
- A crash loop no longer restarts forever: after 3 crashes in a row the gateway boots in safe
  mode (hotspot, Wi-Fi and portal only) and retries a normal boot every 60 minutes (ISS-005).
- The logger, the tag value store and the Modbus client no longer wait forever for their
  locks (100 ms, 1 s, 1 s); a log line that cannot be written in time is dropped and counted
  (`logDropped`) (ISS-005).
- A planned restart (portal save, Reboot, safe-mode retry) no longer fails to boot in the chip's
  ROM ("Checksum failure") and no longer counts as a crash when the watchdog had to finish it;
  before, three such reboots in a row could have put a healthy gateway in safe mode
  (ISS-047, ADR 0013).
- FLOAT32 tags now honour `wordOrder` on reads (they were always read as ABCD), and the
  BADC and DCBA word orders work for UINT32, INT32 and FLOAT32 in both directions (they fell
  back to ABCD) (ISS-007).
- A short, truncated or mismatched Modbus reply now marks the tag invalid, with the reason in
  the log, instead of publishing 0 as a valid value; a BOOL read from a register is
  `register != 0` (it took one bit of the high byte); a write's reply no longer overwrites the
  tag's value (ISS-008, part of ISS-009).
- A read tag configured with a write function code (e.g. 6) no longer writes to the device
  on every scan: the read is refused and logged.
- A tag no longer keeps an old value marked valid when replies stop arriving (request never
  sent, reply lost, Modbus library stuck): a value older than its maximum age (3 scan
  intervals, at least 10 s, longer on a busy bus) is marked invalid and no longer published;
  a read refused by the dispatcher (other than a full queue) invalidates its tag at once (ISS-043, ADR 0014).
- The Wi-Fi station can no longer get stuck: a `WiFi.begin()` that fails at once is retried
  (or, with auto-reconnect off, stopped with a clear log line); a connection that never
  completes is given up after 30 s; an IP gained while waiting to retry now starts MQTT; a lost
  Wi-Fi event is caught by a once-per-second link check (ISS-044, ISS-041, ADR 0017).
- `wifiStatus` in `/api/system` is true only when the station has an IP (it could stay true
  after a disconnect).
- A slave that misses some replies (noisy line, busy slave) no longer makes its values flicker
  between valid and missing: a temporary failure (timeout, broken frame, busy reply, full queue)
  keeps the last good value until a reply comes or its maximum age runs out; refusals and bad
  replies still invalidate at once (ISS-048, ADR 0016).
- One dead Modbus slave no longer takes the whole bus down: health is tracked per slave
  (DOWN after 3 failed requests in a row, probed every 10 s doubling to 5 min, UP on any
  answer); a down slave's tags go invalid at once and are not polled; each tag has at most one
  read in flight, so a dead slave can no longer fill the request queue and starve the others
  (ISS-010, ADR 0015).
- A Modbus library that stops answering while requests wait now restarts the gateway
  ("health_watchdog (modbus)") instead of freezing all values (ISS-043).
- With MQTT auto-reconnect on, a broker connection that has not come back for 5 minutes is
  restarted with the same settings (ISS-043).
- A FLOAT32 reading of NaN or infinity (often a meter's "no reading") now marks the tag
  invalid instead of publishing `null` as a good value.
- Stopping the Modbus request dispatcher no longer deletes its task while it may hold the
  Modbus lock (ISS-041).
- An empty portal username or password in `system_config.json` no longer turns off the portal
  login: at boot both fall back to the recovery login `admin` / `admin` and the fault
  "portal.… empty, defaults used" is reported in `/api/system`; the web server also refuses
  to set up the login with an empty credential (ISS-030).
- A lost network or broker event (event queue full) no longer leaves the gateway connected
  but silent: a lost `MQTT_CONNECTED` used to keep the publisher and subscriber stopped for
  the whole session, a lost `NETWORK_UP` kept MQTT down until the next Wi-Fi flap. The
  supervisor now reads the Wi-Fi and MQTT link state every second and corrects it within
  about 1 s; a failed post logs "post failed, supervisor polls the link" (ISS-040, ADR 0018).

### Added
- `/api/system` `health.safeMode.configDefaults`, `configDefaultsReason`, `streakLowered`;
  portal banner and save confirmation on a defaults boot (ADR 0022). Fault build:
  `fault crash-config on|off`.
- Optional tag field `acceptRetained` (default `false`, ADR 0019).
- Fault build only: `fault drop-event <network-up|network-down|mqtt-connected|
  mqtt-disconnected|all-link|none>` drops the next post of that event, to test ISS-040 on
  hardware.
- `/api/system` `wifiStationDisabled`; the dashboard shows "Station off (no SSID set)" (ISS-044).
- `GET /api/system` reports why the previous run ended and the boot history (`health`:
  reset reason, boot/crash/brownout counters, crash streak, last crash with the task name,
  safe mode), the watchdog status (`watchdog`) and `logDropped`; `boot.safeMode` and
  `boot.notRunTotal`. Existing fields are unchanged (ISS-005).
- `POST /api/system/normal-boot` restarts normally from safe mode (409 outside safe mode).
  The dashboard shows a safe-mode banner with a "Restart normally" button and a Device
  Health card (ISS-005).
- Build environment `esp32-s3-relay-1ch-faultinject` for hardware tests of the watchdog and
  safe mode (serial fault console); not for production.
- `GET /api/system` reports configuration problems (`config`) and boot step failures
  (`boot`); the portal dashboard shows them in a warning banner. Existing fields are unchanged.
- At boot, an unusable `system_config.json` or `tag_config.json` falls back to its last good
  copy (`.bak`) before defaults; `/api/system` reports it as `systemFromBackup` /
  `tagsFromBackup`, and `GET /api/config` returns the loaded copy (ISS-002).
- JSON replies for configuration saves: 400 with the rejection reasons, 409 busy or upload
  expired, 413 too large, 500 storage failure, 503 not enough memory (`Retry-After`) or
  already rebooting (ISS-002).
- `/api/system` `config.fsFormatted`; the dashboard says when the filesystem was formatted.
- `npm run dev` proxies `/api` to a device (`GATEWAY_URL`), so portal pages can be developed
  against real data without flashing.

### Changed
- `mqtt.cleanSession` defaults to `true` and is ignored for the connection (always clean,
  ADR 0019); a `false` in the file logs one WARN at boot. The portal's "Clean Session" toggle
  is removed.
- `tagId` is limited to 0..2147483647 (the top bit marks Modbus write requests).
- One log line per MQTT write: the subscriber's "Command dispatched" and the dispatcher's
  "Dispatching MODBUS write" lines are DEBUG; the result line is INFO/WARN.
- Wi-Fi: an empty `wifi.ssid` in `system_config.json` now leaves the station off (hotspot and
  portal only) with a config fault, instead of trying to connect. A `wifi.password` of 1-7
  characters is a boot fault and is rejected on save (WPA2: empty or 8-64); `reconnectTimeoutMs`
  must be at least 1000 (upgrade note: a stored value below 1000 now loads as the default
  20000 with a fault; set it to 1000 or more). The default Wi-Fi password is empty (open
  network) instead of `1234`.
  The portal accepts an empty Wi-Fi password and no longer trims the SSID or password.
- With `wifi.autoReconnect` off the station no longer pretends to be online after the link is
  lost: it stops (no reconnect, as configured). An associated station that loses its IP waits
  for DHCP; with auto-reconnect on it retries after 30 s without an IP (ISS-044, ADR 0017).
- `MODBUS_NETWORK_DOWN` is posted only when all Modbus slaves are down (it used to flip with every
  failed request), and Modbus no longer posts `SYSTEM_FAULT` (ISS-010).
- **FLOAT32 word order** (upgrade note): FLOAT32 tags are now read in their configured
  `wordOrder`, default `WORD_CDAB`. A float tag without `wordOrder` that showed correct values
  before is a big-endian device: set `"wordOrder": "WORD_ABCD"` on it, or it will read wrong.
  Likewise, UINT32/INT32/FLOAT32 tags set to `WORD_BADC` or `WORD_DCBA` were read as ABCD
  before; if such a tag showed correct values, set it to `WORD_ABCD`.
- STRING Modbus tags, and numeric tags read with FC01/FC02, are no longer polled (they could
  never be decoded): the read is refused and logged.
- Modbus writes whose function code does not fit the tag's data type and quantity are refused
  (e.g. FLOAT32 via FC06, which wrote half the value; BOOL via FC06/FC10, which always wrote 0;
  a numeric tag via FC05).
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
  `multipart/form-data`.
- **Multipart tag uploads are refused** (breaking for `curl -F` scripts): `POST
  /api/upload-tags` with `multipart/form-data` answers 415 with a hint; send the file as the
  raw body (`curl --data-binary @tag_config.json -H "Content-Type: application/json" ...`).
  Size limits are unchanged for raw uploads (ADR 0009).
- New web replies: 408 when a request body does not arrive in time (about 15 s of silence or
  60 s in total), 503 JSON (`Retry-After: 5`) when a body buffer cannot be allocated (was a
  text/html 400), 413 for a body over 1 KB on a route that takes none.
- The web portal is built into the firmware and served compressed from flash; the LittleFS
  image (`littlefs.bin`, `data/`) holds configuration only, and the portal build output moved
  from `data/index.html` to `portal/build/index.html`. A portal change now ships as a firmware
  update (ADR 0006).
- `GET /api/config` returns the configuration the device is running (defaults included,
  unknown keys dropped) instead of the stored file; it works when no file exists.
- Boot mounts LittleFS with an explicit probe instead of `LittleFS.begin(true)`.
- New first boot steps "health record" and "monitor start". The hardware task watchdog
  timeout is 10 s instead of 5 s and also watches core 1; the Arduino `loop()` task is
  deleted after setup. The device keeps a small boot record in NVS (namespace `health`).
  Requests queued in the Modbus dispatcher are dropped when it restarts (ISS-005).

## [0.1.0] - 2026-11-17

Initial import: pinned dependencies, native unit tests, CI, README; core and Nextion
modules removed; placeholder credentials.
