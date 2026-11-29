# Issues and planned work

Known bugs (`ISS-nnn`) and planned features (`FEAT-nnn`). IDs are never reused.

- **Severity:** `critical` = device can stop working or need USB recovery · `high` = wrong
  data, wrong actuation or unsafe behaviour · `medium` = robustness/security gap ·
  `low` = cleanup.
- **Status:** `open` → `in progress (<branch>)` → `fixed (<branch or PR>)`. Fixed entries are
  removed when the release that contains them is cut (the CHANGELOG keeps the record).
- **Module** names match `.claude/modules.json`. An issue spanning modules lists them in
  the order the work should happen; split it per module when it is picked up.
- "Done when" is the acceptance criterion: a test that proves it, where one is possible.

Source: full code review on 2026-11-29 (firmware at `d1bb687`). Line references are from
that revision.

---

## Bugs

### ISS-001 · config, system, web · critical · fixed (`fix/iss-001-safe-boot`)
**Device does not boot when config is missing or invalid.** A missing or corrupt config file
made `config_init` fail and `setup()` return before Wi-Fi or the web server started
(`src/main.cpp:200`): no hotspot, no portal, USB the only recovery. (Correction: the original
review said `data/tag_config.json` is 0 bytes; it has always been `[]`, a valid array. It was
kept as `[]`; `tags.json` stays the example file.)
Done when: missing, empty, corrupt or schema-invalid config files fall back to safe defaults
(invalid tags skipped), the setup hotspot and portal always come up, and the fault is
visible in `/api/system`. Host tests cover each bad-file case. The shipped
`data/tag_config.json` is a valid array.
Verified: host tests (`test_config_parse`, `test_system_boot`, `test_system_boot_table`,
`test_web_status`), firmware build, per-step and end-to-end reviews. **Not verified on
hardware** yet (`hardware-test` checklist test 2). Known limits: a corrupt LittleFS partition
(ISS-029); recovery login is `admin`/`admin` when `system_config.json` is unreadable
(documented in README; see Q-007).

### ISS-002 · config, web · critical · open
**Config writes are not atomic or validated.** `POST /api/config` and `/api/upload-tags`
overwrite the file in place (`src/web_server.cpp:76`, `:103`), accept any JSON (`{}` too),
and the tag upload replies "ok" and reboots even if the write failed. `http_client_service`
tag download does the same. A power cut during a write, or a bad upload, leads to ISS-001.
Done when: write `.tmp` → validate → rename, keep `.bak` of the last good file, reject
invalid content with 400 and do not reboot, report upload failures.

### ISS-003 · config · high · open
**Incomplete validation of tag and system config content.** Done by ISS-001: invalid/missing/
duplicate `tagId`, unknown `dataType`, `quantity` mismatch, missing `modbus` block, slaveId
outside 1..247, invalid address/functionCode, empty topic, out-of-range numbers, over-long
strings. Still open: duplicate `topic`; function code vs `access` (e.g. a write FC on a
READ_ONLY tag); missing system fields are filled with defaults without a fault, so a
truncated file or `{}` reports `config.ok=true` (record at least wifi.ssid, mqtt.broker and
portal credentials as faults); empty portal username/password is accepted (see ISS-030).
Done when: a host-tested validator rejects/skips each remaining case with a logged reason.

### ISS-004 · config · low · open
`tag_find_by_id(uint16_t)` while `tagId` is `uint32_t` (`include/tag_registry.h`): IDs above
65535 never match.

### ISS-005 · system · critical · open
**No watchdog, no reset-reason or boot-loop tracking.** Tasks are not on the task
watchdog; `fault_handler` (`src/main.cpp:29`) only logs for most errors and leaves the device
half-initialised forever.
Done when: long-running tasks are watched, the reset reason and a boot counter are stored
and exposed in `/api/system`, repeated boot failures enter a safe mode with portal only.

### ISS-006 · mqtt, acquisition, network, system · high · open
**Task stop/start race in every service.** `*_stop()` only sets a flag and returns. A stop
followed quickly by start creates a second task while the first still runs:
duplicate publishes (publisher sleeps up to 20 s), and the old MQTT task calls
`gClient.disconnect()` on the new session (`src/mqtt_service.cpp:126`). Wi-Fi/broker flaps
make this likely in the field. Affects mqtt_service, publisher, subscriber, acquisition,
http_client_service, alert_service.
Done when: `stop()` waits (bounded) for the task to exit, `start()` refuses while a task is
alive, long sleeps are interruptible (pattern in the `firmware-conventions` skill). Tested
with a host-level lifecycle test where possible, and checklist test 4 in `hardware-test`.

### ISS-007 · modbus · high · open
**FLOAT32 read ignores word order; BADC/DCBA not decoded.** `on_modbus_data` reads floats
with `response.get(3, float)` (`src/modbus_service.cpp:65`) while writes apply the
configured order. Project default is CDAB, so CDAB float devices read garbage. BADC and
DCBA fall back to ABCD in `modbus_codec` (tests already skipped for them).
Done when: one host-tested decode path handles all four orders for UINT32/INT32/FLOAT32;
the skipped tests pass.

### ISS-008 · modbus · high · open
**Modbus responses are not length-checked.** eModbus `get()` returns 0 when the value does
not fit, so a short frame or a tag whose `quantity` does not match its type publishes 0 as a
valid value. BOOL from FC03/04 takes `byte & 1` of the high byte.
Done when: decode checks `size()` and `byteCount` against the request and marks the tag
invalid on mismatch; BOOL from registers is `reg != 0`; host tests with truncated frames.

### ISS-009 · modbus · high · open
**Write responses are treated as reads.** FC05/06/10 echoes go through `on_modbus_data` and
are decoded as values (wrong value, marked valid). Write success/failure is never reported.
Read and write requests use the same token (`tagId`), so replies can't be told apart.
Done when: tokens encode operation + sequence, write results are routed separately and
reported (see Q-003 for the ack topic).

### ISS-010 · modbus, acquisition · high · open
**One dead slave marks the whole bus down; no backpressure.** Any single error posts
MODBUS_NETWORK_DOWN + SYSTEM_FAULT, the next success posts UP (event flapping with several
slaves). The scan queues every tag every interval regardless of pending requests; with
`tags × timeout > scanInterval` the eModbus queue (limit 100) fills.
Done when: health per slave with backoff for dead slaves, a tag is not re-queued while its
previous request is pending, the scan always finishes within its interval.

### ISS-011 · modbus · medium · open
RS485 DE/RE (RTS) pin hardcoded to 21 (`src/modbus_service.cpp:15`); not configurable.

### ISS-012 · mqtt · high · open
**Subscriber rejects READ_WRITE tags** (`src/subscriber.cpp:68` accepts only WRITE_ONLY).
Related design gap: a tag has one `topic` and one `topicType`, so a READ_WRITE tag cannot
both publish and accept commands (see Q-002).

### ISS-013 · mqtt · high · open
**Commands are not safe.** Retained or queued messages are re-applied on every reconnect
(`cleanSession:false`, QoS 1): actuators get re-written. Command values are not type- or
range-checked (70000 into UINT16 wraps). Blocked on Q-001.
Done when: retained commands follow the Q-001 decision, values are validated against the
tag type, rejected commands are logged and (after Q-003) acknowledged.

### ISS-014 · mqtt · medium · open
`onMessage` lambda declares `(topic, payload, int qos, bool retain, bool dup)`; the library
signature is `(topic, payload, int retain, int qos, bool dup)` (`src/mqtt_service.cpp:198`).
qos and retain are swapped. Latent today, needed by ISS-013.

### ISS-015 · mqtt · medium · open
TLS cannot work: `caCert` is never loaded from config. Broker URI buffer is 64 chars and
silently truncates long hostnames (`MAX_URI_LENGTH`, `src/mqtt_service.cpp:11`).

### ISS-016 · mqtt · medium · open
Graceful stop leaves the retained status topic at `{"value":1}` (LWT only fires on unclean
disconnects). Messages are dropped silently while disconnected: no counter (store-and-forward
is FEAT-001).

### ISS-017 · web · high · open
**Secrets exposed by the portal.** `GET /api/config` returns Wi-Fi and MQTT passwords in
clear text; basic auth over plain HTTP; default portal credentials.
Done when: passwords are write-only through the API (masked on GET, empty on POST =
unchanged); first-boot credential change is enforced or credentials are per device (Q-007).

### ISS-018 · web · medium · open
Portal firmware upload calls `/api/update` (`portal/src/api/ota.js`), which the firmware does
not implement: the request hits the captive-portal redirect. Depends on the OTA decision
(Q-005).

### ISS-019 · web · low · open
Unknown paths redirect to `http://192.168.4.1/` also for clients on the STA network.
Reboot after save is done with `vTaskDelay(2000)` inside the httpd handler (blocks the
server); use a one-shot timer.

### ISS-020 · network · medium · open
Setup hotspot SSID `Xpredict_Gateway` and password are the same for every unit
(`src/wifi_service.cpp:26`). See Q-009.

### ISS-021 · network · medium · open
While STA keeps retrying a missing AP, the soft-AP follows the scan across channels and
portal clients drop.

### ISS-022 · network · low · open
Wi-Fi state enum (200..203) overlaps the dispatcher state enum (200..203): ambiguous logs.

### ISS-023 · network · medium · open
`http_client_service` (OTA and tag download) is not wired in; HTTP without TLS or image
signature; no OTA rollback (`esp_ota_mark_app_valid_cancel_rollback`). Depends on Q-005.

### ISS-024 · system · low · open
`include/logger.h` includes `ModbusClientRTU.h`, `acquisition.h` and itself: every file
pulls in eModbus. INFO logging of every publish/reply can block on USB-CDC with no host.

### ISS-025 · mqtt, config, web · low · open
Deprecated ArduinoJson 7 APIs (`StaticJsonDocument`, `containsKey`) in publisher,
subscriber, alert_service, config_service.

### ISS-026 · system, web · medium · open
**Version is defined in several places and they disagree:** tag `v0.1.0`,
`GATEWAY_VERSION "3.4.2-dev"`, portal sidebar `v2.1.0`, `portal/package.json` `1.0.0`.
Done when: version injected at build time from `git describe` (ADR-0003); portal shows the
value from `/api/system`.

### ISS-027 · release · medium · open
CI has no release job: on a `v*` tag, build, check tag == firmware version, and attach
versioned binaries + SHA-256 to a GitHub Release (`docs/VERSIONING.md` §7). Not a firmware
module: done in the main session.

### ISS-028 · acquisition · low · open
`changed` flag in `tag_runtime` is set on every read and never used (no report-by-exception;
see FEAT-004).

### ISS-029 · config, web · high · open
**Corrupt filesystem is silently reformatted and the portal page is lost.**
`LittleFS.begin(true)` (`src/config_service.cpp`) formats the partition when mount fails. The
device then reports "file missing" instead of a filesystem fault, and `GET /` returns 404
because `index.html` was erased; only `/api/system` remains. Found in the ISS-001 review.
Done when: mount without auto-format, format explicitly and record a file-level fault
("LittleFS formatted"); the web server serves a minimal built-in page at `/` when
`index.html` is missing (status link, plain config form).

### ISS-030 · config, web · high · open
**Empty portal credentials disable authentication.** `"portal":{"password":""}` is accepted,
and PsychicHttp's AuthenticationMiddleware skips auth when username or password is empty:
the whole portal, including `GET /api/config` with Wi-Fi/MQTT passwords, is open on the
hotspot. Done when: empty credentials are rejected (default + fault) in config parsing and
`web_server_init` refuses them.

### ISS-031 · modbus, acquisition · low · open
If `modbus init` fails at boot, acquisition still runs and every scan logs 2–3 ERROR lines per
Modbus tag forever (`modbus_read_request` "Invalid state" + dispatcher errors): a hot-path
log flood (USB-CDC can block, ISS-024). Done when: the not-initialised state is logged once,
or Modbus tags are skipped while Modbus is not initialised.

### ISS-032 · network · low · open
`wifi_init` returns early on SoftAP or queue failure without cleaning up the timer/queue or
setting a state that allows a retry (`src/wifi_service.cpp`). No crash (wifi start is then
skipped by the boot table), but no recovery either.

### ISS-033 · web · medium · open
Portal hygiene found in the ISS-001 web step: `showToast` puts its message into `innerHTML`
(`portal/src/components/toast.js:12`), unsafe if ever given device text; the dashboard only
logs a failed `/api/system` fetch to the console instead of showing a toast. The static
`/api/system` response buffer in `src/web_server.cpp` assumes PsychicHttp runs handlers on
one task: add `#ifdef ENABLE_ASYNC #error ...` or a mutex. `src/main.cpp:142` still has an
outdated comment "web_server_init does not check".

---

## Planned features

| ID | Module(s) | Feature | Depends on |
|---|---|---|---|
| FEAT-001 | mqtt | Store-and-forward buffer for telemetry while offline | Q-008 |
| FEAT-002 | modbus, config | Block reads (several registers per request, grouped per slave) | Q-002 |
| FEAT-003 | config, acquisition | Scaling, offset and units per tag | Q-002 |
| FEAT-004 | acquisition, mqtt | Report by exception with deadband, plus periodic full publish | |
| FEAT-005 | system, mqtt | NTP time and quality flag in payloads | Q-006, Q-003 |
| FEAT-006 | mqtt, system | Gateway health topic (uptime, heap, RSSI, counters, reset reason) | Q-003 |
| FEAT-007 | config | `configVersion` and migration on load | |
| FEAT-008 | network, web | OTA with rollback (portal upload and/or remote) | Q-005 |
| FEAT-009 | mqtt, config | Remote configuration over MQTT | Q-003 |
| FEAT-010 | modbus | Modbus TCP client | |
| FEAT-011 | network | Ethernet and/or LTE with failover | Q-004 |
| FEAT-012 | system, web | Persistent event log viewable in the portal | |
| FEAT-013 | web | Live tag values page in the portal | |
