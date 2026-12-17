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
`test_web_status`), firmware build, per-step and end-to-end reviews, and **on hardware**
(owner, 2026-12-01: boot with missing/empty/corrupt/wrong-root tag file, invalid tags, corrupt
system file, wrong-type field, `.bak` fallback, leftover `.tmp`; all as expected). Known
limits: a corrupt LittleFS partition
(ISS-029); recovery login is `admin`/`admin` when `system_config.json` is unreadable
(documented in README; see Q-007).

### ISS-002 · config, web · critical · fixed (`fix/iss-002-atomic-config-writes`)
**Config writes are not atomic or validated.** `POST /api/config` and `/api/upload-tags`
overwrote the file in place, accepted any JSON (`{}` too), and the tag upload replied "ok"
and rebooted even if the write failed. A power cut during a write, or a bad upload, lost the
working configuration.
Done when: write `.tmp` → validate → rename, keep `.bak` of the last good file, reject
invalid content with 400 and do not reboot, report upload failures.
Verified: host tests (`test_config_store` incl. a power cut after every FS operation of a
save, `test_config_parse`, `test_web_config_api`, `test_web_tag_upload`), firmware and portal
builds, per-step and end-to-end reviews, and **on hardware** (owner, 2026-12-01: portal
saves, rejected saves with reasons and no reboot, bad tag upload, SERIAL_8N2, power cuts
during a tag upload and right after a save, closing the browser mid-upload; all as
expected). Remaining parts tracked
separately: the unused `http_client_service` tag download (ISS-035) and a client that
disconnects mid multipart upload or stalls (ISS-034).

### ISS-003 · config · high · open
**Incomplete validation of tag and system config content.** Done by ISS-001: invalid/missing/
duplicate `tagId`, unknown `dataType`, `quantity` mismatch, missing `modbus` block, slaveId
outside 1..247, invalid address/functionCode, empty topic, out-of-range numbers, over-long
strings. Duplicate `topic`: done in `fix/iss-013-command-safety` (later duplicate skipped at boot, save
rejected); topics over 127 bytes or with `+`/`#` are skipped / rejected too. Still open: a
NUL inside a JSON topic string cuts the topic instead of rejecting it; a tag topic equal to the gateway status topic
`<clientId>/MQTT-YT-300` is not detected; function code vs `access` (e.g. a write FC on a
READ_ONLY tag); missing system fields are filled with defaults without a fault, so a
truncated file or `{}` reports `config.ok=true` (record at least wifi.ssid, mqtt.broker and
portal credentials as faults). (Empty portal username/password: fixed by ISS-030.)
Also: control characters (< 0x20) are accepted in config strings such as the SSID and
passwords (`GET /api/config` escapes them since ISS-029, but rejecting them is cleaner).
Done when: a host-tested validator rejects/skips each remaining case with a logged reason.
The runtime now refuses such reads and mismatched writes (ISS-008); the load-time check should
use the same rules (`modbus_is_read_fc`, `modbus_write_fc_fits` in `src/modbus_codec.cpp`) so
the tag is reported as a config fault instead.
A 64-character `wifi.password` is taken by the driver as a hex key but non-hex is accepted.

### ISS-004 · config · low · open
`tag_find_by_id(uint16_t)` while `tagId` is `uint32_t` (`include/tag_registry.h`): IDs above
65535 never match.

### ISS-005 · system · critical · fixed (`fix/iss-005-watchdog-safe-mode`)
**No watchdog, no reset-reason or boot-loop tracking.** Tasks are not on the task
watchdog; `fault_handler` (`src/main.cpp:29`) only logs for most errors and leaves the device
half-initialised forever.
Done when: long-running tasks are watched, the reset reason and a boot counter are stored
and exposed in `/api/system`, repeated boot failures enter a safe mode with portal only.
Note: the LittleFS format at boot calls `enableCore0WDT()`, which re-adds IDLE0 to the task
watchdog unconditionally (`src/config_service.cpp`); account for it when configuring the TWDT.
Fixed (ADR 0012): a monitor task keeps one software watchdog per task (supervisor 15 s,
mqtt 90 s, subscriber 30 s, Wi-Fi 15 s, publisher, acquisition, dispatcher 10 s, boot 60 s);
only the monitor, IDLE0 and IDLE1 are on the hardware TWDT (10 s); `loop()` deletes the
Arduino loop task. Each boot records the reset reason and class, counters and the crash
streak (NVS + RTC mirror); 3 crashes in a row → safe mode (recovery steps only), one normal
attempt after any planned restart, automatic retry after 60 min, stable after 10 min. All
firmware restarts go through `system_restart()`. `/api/system` `health`, `watchdog`,
`logDropped`; `POST /api/system/normal-boot`; dashboard banner and Device Health card.
Verified: host tests (`test_system_health_record`, `test_system_watch`, `test_system_task`,
`test_system_boot*`, `test_web_status`, `test_tag_runtime_limit`), firmware builds, a review
per step. Hardware (owner's board, 2026-12-05, fault build): test 14 pass for Acquisition,
supervisor, wifi and protocol_dispatcher (WARN at half the budget, restart within budget + 1 s,
crash recorded with the task name; one of them still finished through the RTC watchdog and was
correctly a crash); test 15 pass (hang
monitor, spin core 0, spin core 1: TWDT after ~10 s, `task_wdt`, crash); test 16 pass (3 panics
→ safe mode, 10 field steps not run); test 17 pass (retry after 120 s → normal boot, streak
kept; once stable, cleared); test 18 pass ("Restart normally" → `user_normal_boot`, planned,
streak kept); test 19 failed at first (ISS-047), pass after the fix. Still open: test 14 for mqtt_task,
publisher and subscriber (need a reachable access point and broker), test 20 (24 h soak), and
the on-target test `test_system_task_target`.

### ISS-006 · mqtt, acquisition, network, system · high · fixed (`fix/iss-006-task-lifecycle`)
**Task stop/start race in every service.** `*_stop()` only sets a flag and returns. A stop
followed quickly by start creates a second task while the first still runs:
duplicate publishes (publisher sleeps up to 20 s), and the old MQTT task calls
`gClient.disconnect()` on the new session (`src/mqtt_service.cpp:126`). Wi-Fi/broker flaps
make this likely in the field. Affects mqtt_service, publisher, subscriber, acquisition,
http_client_service, alert_service.
Done when: `stop()` waits (bounded) for the task to exit, `start()` refuses while a task is
alive, long sleeps are interruptible (pattern in the `firmware-conventions` skill). Tested
with a host-level lifecycle test where possible, and checklist test 4 in `hardware-test`.
Fixed (ADR 0010, 0011): shared helper `system_task` used by mqtt_service, publisher,
subscriber, acquisition, wifi and alert_service; a supervisor task is the only runtime caller
of start/stop; MQTT stops with `forceStop()` (bounded) and posts CONNECTED/DISCONNECTED in
pairs. Verified: host tests (`test_system_task`, `test_system_supervisor`,
`test_system_boot_table`), firmware build, a review per step. **Not verified on hardware**:
the on-target stress test (`pio test -e esp32-s3-relay-1ch -f test_system_task_target`),
checklist tests 3 and 4 (log lines to look for: supervisor "Starting/Stopping <svc>", one
"[MQTT-CLIENT] Task started" per "Starting mqtt", no duplicate telemetry, a command works after
the last reconnect), and that portal clients stay connected while the STA is switched off.
Not converted, unused at runtime: `http_client_service` (waits for Q-005, ISS-023); tracked in
ISS-041. The protocol dispatcher was converted with ISS-005.

### ISS-007 · modbus · high · fixed (`fix/iss-007-008-modbus-decode`)
**FLOAT32 read ignores word order; BADC/DCBA not decoded.** `on_modbus_data` reads floats
with `response.get(3, float)` (`src/modbus_service.cpp:65`) while writes apply the
configured order. Project default is CDAB, so CDAB float devices read garbage. BADC and
DCBA fall back to ABCD in `modbus_codec` (tests already skipped for them).
Done when: one host-tested decode path handles all four orders for UINT32/INT32/FLOAT32;
the skipped tests pass.
Fixed: `modbus_decode_read()` and shared reorder helpers in `src/modbus_codec.cpp`; encoders
handle all four orders too. The two skipped tests pass (`test_modbus_codec`, 73 tests).
**Not verified on hardware** (Modbus simulator, see `hardware-test`).

### ISS-008 · modbus · high · fixed (`fix/iss-007-008-modbus-decode`)
**Modbus responses are not length-checked.** eModbus `get()` returns 0 when the value does
not fit, so a short frame or a tag whose `quantity` does not match its type publishes 0 as a
valid value. BOOL from FC03/04 takes `byte & 1` of the high byte.
Done when: decode checks `size()` and `byteCount` against the request and marks the tag
invalid on mismatch; BOOL from registers is `reg != 0`; host tests with truncated frames.
Fixed: the decoder checks function code, byteCount and length against the request; a bad
reply posts a failure (tag invalid) with a rate-limited reason. Reads with a write function
code are refused (`modbus_is_read_fc`), writes that do not fit type and quantity too
(`modbus_write_fc_fits`). **Not verified on hardware.**

### ISS-009 · modbus · high · open
**Write responses are treated as reads.** FC05/06/10 echoes go through `on_modbus_data` and
are decoded as values (wrong value, marked valid). Write success/failure is never reported.
Read and write requests use the same token (`tagId`), so replies can't be told apart.
Done when: tokens encode operation + sequence, write results are routed separately and
reported (see Q-003 for the ack topic).
Partly fixed with ISS-008: write echoes are recognised and no longer decoded as values. Since `fix/iss-013-command-safety` (ADR 0021):
write requests carry a token bit, a write echo, exception, timeout or unexpected reply only
logs ("Write to <tag> confirmed / failed") and never touches the tag's read value or pending
read. Still open: no sequence number in the token (a late read reply after a re-poll can
overwrite a newer value); results are not reported over MQTT (Q-003); READ_WRITE tags can never be written (the subscriber accepts only WRITE_ONLY tags and
a tag has one `functionCode`, see Q-002).

### ISS-010 · modbus, acquisition · high · fixed (`fix/iss-010-slave-health`)
**One dead slave marks the whole bus down; no backpressure.** Any single error posts
MODBUS_NETWORK_DOWN + SYSTEM_FAULT, the next success posts UP (event flapping with several
slaves). The scan queues every tag every interval regardless of pending requests; with
`tags × timeout > scanInterval` the eModbus queue (limit 100) fills.
Done when: health per slave with backoff for dead slaves, a tag is not re-queued while its
previous request is pending, the scan always finishes within its interval.
Since ISS-043: on such an overloaded bus the tags at the end of the list get "eModbus queue
full" on most scans and are marked invalid at once (before they kept a lagging value), and a
reply that waited in the backlog still gets a fresh timestamp, which the age limit cannot see.
Fixed (ADR 0015): per-slave health (`src/modbus_health.cpp`, 37 tests), poll decisions and
pending marks in acquisition (`src/acquisition_sched.cpp`, 37 tests), bus-level events only.
Left: a pass can still take 500 ms per tag if the dispatcher itself is stuck (its watchdog
restarts the gateway); with more than about 100 read tags the extra reads are refused each
scan; a dropped reply blocks that tag's re-read until its max age. **Not verified on
hardware** (`hardware-test` tests 5 and 6).

### ISS-011 · modbus · medium · open
RS485 DE/RE (RTS) pin hardcoded to 21 (`src/modbus_service.cpp:15`); not configurable.

### ISS-012 · mqtt · high · open
**Subscriber rejects READ_WRITE tags** (`src/subscriber.cpp:68` accepts only WRITE_ONLY).
Related design gap: a tag has one `topic` and one `topicType`, so a READ_WRITE tag cannot
both publish and accept commands (see Q-002).

### ISS-013 · mqtt · high · fixed (`fix/iss-013-command-safety`)
**Commands are not safe.** Retained or queued messages are re-applied on every reconnect
(`cleanSession:false`, QoS 1): actuators get re-written. Command values are not type- or
range-checked (70000 into UINT16 wraps). Decided (Q-001 → ADR 0019): retained commands are
ignored unless the tag sets `acceptRetained: true`; broker-queued commands are not acted on,
whatever `cleanSession` says. Needs ISS-014 first.
Done when: retained and queued commands follow ADR 0019, values are validated against the
tag type, rejected commands are logged and (after Q-003) acknowledged.
Fixed (ADR 0019): always a clean session (`mqtt.cleanSession` ignored, default true, portal
toggle removed); retained commands ignored unless `acceptRetained`; `subscriber_command_decode()`
checks tag, payload, type and range (61 host tests); one WARN per rejection; topics over 127
chars dropped. Related fixes on the branch: 32-bit tag lookup (`tagId` capped at 2147483647),
duplicate topics rejected (ISS-003 part), failed writes keep the tag value (ISS-009 part, ADR
0021). The acknowledgement moves to ISS-009 (Q-003). **Not verified on hardware**: a retained
command (ignored, WARN), an out-of-range command (rejected), a command sent while the gateway
was offline (not applied after reconnect), a write refused by the slave (tag stays valid,
"Write to ... failed").

### ISS-014 · mqtt · medium · fixed (`fix/iss-013-command-safety`)
`onMessage` lambda declares `(topic, payload, int qos, bool retain, bool dup)`; the library
signature is `(topic, payload, int retain, int qos, bool dup)` (`src/mqtt_service.cpp:198`).
qos and retain are swapped. Latent today, needed by ISS-013.
Fixed: library order in the lambda, copy in the pure `mqtt_rx_copy()` (`test_mqtt_rx`).

### ISS-015 · mqtt · medium · open
TLS cannot work: `caCert` is never loaded from config. Broker URI buffer is 64 chars and
silently truncates long hostnames (`MAX_URI_LENGTH`, `src/mqtt_service.cpp:11`).

### ISS-016 · mqtt · medium · open
Graceful stop leaves the retained status topic at `{"value":1}` (LWT only fires on unclean
disconnects). Messages are dropped silently while disconnected: no counter (store-and-forward
is FEAT-001).

### ISS-017 · web · medium · open (deferred by owner, 2026-12-14)
**Secrets exposed by the portal.** `GET /api/config` returns Wi-Fi and MQTT passwords in
clear text; basic auth over plain HTTP; default portal credentials.
Done when: passwords are write-only through the API (masked on GET, empty on POST =
unchanged); first-boot credential change is enforced or credentials are per device (Q-007).
Note (ADR 0008): saves currently reject an empty password and `GET /api/config` returns the
running config incl. passwords; masking and "empty = unchanged" must change both together.
Since ISS-044 an empty `wifi.password` means an open network, so "empty = unchanged" cannot be
used for it: use "key absent or `null` = unchanged" (or an explicit flag) when passwords are
masked. Also: on built-in defaults the station now tries to join an open network named "abcd"
(the old default password "1234" could never connect); consider keeping the station off on
defaults (Q-007).

Owner decision (2026-12-14): showing the Wi-Fi and MQTT passwords in the portal is accepted for
the first delivery; not part of the must-fix list. Mitigation: per-unit hotspot credentials
(ISS-020) and a changed portal login on every unit. Revisit with Q-007.
### ISS-018 · web · medium · open
Portal firmware upload calls `/api/update` (`portal/src/api/ota.js`), which the firmware does
not implement: the request hits the captive-portal redirect. Depends on the OTA decision
(Q-005). More important since ADR 0006: portal changes now ship with firmware updates.

### ISS-019 · web · low · open
Unknown paths redirect to `http://192.168.4.1/` also for clients on the STA network.
(The reboot half is fixed by ISS-002: reboots are scheduled with an esp_timer, no
`vTaskDelay`/`esp_restart` in handlers.)

### ISS-020 · network · high · fixed (`fix/iss-020-hotspot-credentials`)
Setup hotspot SSID `Xpredict_Gateway` and password are the same for every unit
(`src/wifi_service.cpp:130`), and the hotspot stays on in normal operation: one leaked
password opens the gateway at every customer site. Decided (Q-009 → ADR 0020): SSID with the
last 4 MAC hex digits, password derived from the factory MAC and a build-time secret key (not
in git; a release build without it fails), printed in the boot log, `scripts/` tool to
recompute it. Done when: two units flashed with the same image show different SSIDs and
passwords, the derivation is host-tested with a fixed test key, and the build fails without
the key.
Fixed (ADR 0020): `src/wifi_hotspot_cred.cpp` (portable SHA-256/HMAC, FIPS 180-4 and RFC 4231
known answers, shared vector with `scripts/hotspot_password.py`, 22 host tests); key from
`secrets/hotspot_key.txt` through `scripts/hotspot_key_embed.py`; password printed once on USB
serial; no hotspot if the factory MAC is unreadable. Also fixed: `WiFi.persistent(false)` ran
after the first `WiFi.mode()`, so every boot wrote the AP and station credentials to the
driver's NVS. **Not verified on hardware**: two units show different SSIDs/passwords, the
script reproduces them from the logged MAC, and the hotspot works in safe mode
(`hardware-test` test 33).

### ISS-021 · network · medium · open
While STA keeps retrying a missing AP, the soft-AP follows the scan across channels and
portal clients drop. When the hotspot is on (always today; only without Wi-Fi config, for N
minutes after boot, or on a button) is still open (left over from Q-009, ADR 0020); switching
it off in normal operation would also avoid this.

### ISS-022 · network · low · fixed (`fix/iss-006-task-lifecycle`)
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
CI has no release job: on a `v*` tag, build, check tag == firmware version, and create the
GitHub Release without `firmware.bin` (it holds the hotspot key, `docs/VERSIONING.md` §7). Not a firmware
module: done in the main session.

### ISS-028 · acquisition · low · open
`changed` flag in `tag_runtime` is set on every read and never used (no report-by-exception;
see FEAT-004).

### ISS-029 · config, web · high · fixed (`fix/iss-029-fs-format-embedded-portal`)
**Corrupt filesystem is silently reformatted and the portal page is lost.**
`LittleFS.begin(true)` formatted the partition on any mount failure; the device then reported
"file missing" instead of a filesystem fault, and `GET /` returned 404 because `index.html`
was erased. Found in the ISS-001 review.
Done when (revised by ADR 0006): mount without auto-format; retry, then format only an
unreadable or blank partition and report it ("LittleFS unreadable, formatted (config lost)" /
"LittleFS empty, formatted (first boot)", `config.fsFormatted`); the portal is built into the
firmware, so `/` and the settings form work after a format.
Verified: host tests (`test_config_mount`, `test_config_json`, `test_web_portal`,
`test_web_config_get`, `test_web_status`), firmware and reproducible portal builds, reviews.
**Not verified on hardware** (`hardware-test` checklist tests 11-13). Known limit: esp_littlefs
1.14.1 reports flash I/O errors, lfs cache allocation failures and on-disk version mismatches
as ESP_FAIL too, so after two attempts they lead to a format like real corruption.

### ISS-030 · config, web · high · fixed (`fix/iss-030-empty-portal-credentials`)
**Empty portal credentials disable authentication.** `"portal":{"password":""}` is accepted,
and PsychicHttp's AuthenticationMiddleware skips auth when username or password is empty:
the whole portal, including `GET /api/config` with Wi-Fi/MQTT passwords, is open on the
hotspot. Saves through the portal/API already reject empty credentials (ISS-002); still open:
a file with empty credentials loaded at boot (old file, `uploadfs`). Done when: empty
credentials are rejected at boot (default + fault) in config parsing and `web_server_init`
never sets up the login with them (owner's decision: it substitutes the recovery login
`admin`/`admin` and logs an ERROR instead of failing, since web init is a recovery boot step).
Verified: host tests (`test_config_parse`, `test_config_store` incl. `.bak` and combined
faults, new `test_web_auth`), firmware build, per-step reviews. **Not verified on hardware**:
`uploadfs` a `system_config.json` with an empty portal password, then the portal must ask for
a login, accept `admin`/`admin`, show the fault, and `GET /api/config` without a login must
return 401. Leftovers: ISS-038.

### ISS-031 · modbus, acquisition · low · open
If `modbus init` fails at boot, acquisition still runs and every scan logs 2–3 ERROR lines per
Modbus tag forever (`modbus_read_request` "Invalid state" + dispatcher errors): a hot-path
log flood (USB-CDC can block, ISS-024). Done when: the not-initialised state is logged once,
or Modbus tags are skipped while Modbus is not initialised.

### ISS-032 · network · low · open
`wifi_init` returns early on SoftAP or queue failure without cleaning up the timer/queue or
setting a state that allows a retry (`src/wifi_service.cpp`). No crash (wifi start is then
skipped by the boot table), but no recovery either.

### ISS-033 · web, system · low · open
Portal hygiene. Fixed by ISS-002: toasts use `textContent`, `#error` guards under
`ENABLE_ASYNC` next to the static buffers. Still open: the dashboard only logs a failed
`/api/system` fetch to the console instead of showing a toast; `src/main.cpp:147` has an
outdated comment "web_server_init does not check".

### ISS-034 · web · high · fixed (`fix/iss-034-bounded-body-recv`)
**PsychicHttp 3.1.2 receive loops can block the web server forever.** `httpd_req_recv`
returning 0 (peer closed) or `HTTPD_SOCK_ERR_TIMEOUT` is not treated as an end in
`MultipartProcessor.cpp:70-91` (spins forever), and TIMEOUT is retried forever in the raw
upload loop (`PsychicUploadHandler.cpp:78`) and `PsychicRequest::loadBody`
(`PsychicRequest.cpp:244-256`, which also accepts a partial body). The single httpd task then
never returns: portal and all routes are dead until a reboot (no watchdog yet, ISS-005), and
a multipart tag upload keeps the config upload lock. Mitigated by ISS-002: the portal uploads
tags as a raw body, where a peer close ends in discard; a stalled client still blocks.
Done when: our own bounded receive loop (or a patched/pinned library) treats 0 as closed and
limits TIMEOUT retries for uploads and request bodies; tested with a fake recv.
Fixed (ADR 0009): every route reads its body through `web_recv` (0 = closed, 3 consecutive
5 s timeouts, 60 s overall deadline); no route uses the library loops (not-found included);
multipart uploads get 415; a 401 with a body closes the connection so httpd does not drain
it. Verified: host tests (`test_web_recv`, `test_web_body`, `test_web_tag_upload`), firmware
build, two reviews. **Not verified on hardware**: a script that sends headers with
`Content-Length: 1000` and 10 bytes, then (a) waits, (b) closes, against `POST /api/config`
and `POST /api/upload-tags`, with and without credentials; the portal must answer again
within about 15-20 s (at once for a close), and a tag upload afterwards must work (lock
released); `curl -F` must show the 415 hint. Leftovers: ISS-039.

### ISS-035 · network · medium · open
`src/http_client_service.cpp` tag download (dead code today, see ISS-023) still overwrites
`/tag_config.json` in place (its restart goes through `system_restart()` since ISS-005). Before it is wired in it
must use `config_begin_tags_upload` / `config_tags_upload_write` / `config_commit_tags_upload`
and the web reboot scheduler (or an equivalent system-level one).

### ISS-036 · web · low · open
Web edge cases from the ISS-002 review: a 413 reply followed by closing the socket can be
lost to a TCP reset while the client is still sending (`src/web_server.cpp`; since ISS-034
also the 408/400 after a failed transfer and the 415 for a multipart request over the size
limit; draining 256 KB+ only to refuse it would defeat the limit). (The text/html 400 when a
body cannot be allocated: fixed by ISS-034, now 503 JSON.) From the ISS-029 review: `GET /` always sends gzip
without checking `Accept-Encoding`; after a 200 save with `rebooting:false` (reboot timer
could not be armed, almost unreachable) `GET /api/config` still returns the old running
values until a reboot, so editing again can revert the unsaved-to-RAM fields.

### ISS-037 · web · low · open
Portal pages skip falsy values when filling the forms (`if (m.txPin)`, `if (m.keepAlive)` in
`portal/src/pages/modbus.js:41`, `portal/src/pages/mqtt.js:43`): a valid 0 is not shown, the
field keeps its HTML default, and that default is saved. Done when: forms test for
`undefined`/`null` instead of falsiness.

### ISS-038 · config, web · low · open
Leftovers from ISS-030. The recovery login `admin`/`admin` is defined twice:
`kDefaultPortalUsername/Password` (file-static, `src/config_parse.cpp`) and
`WEB_AUTH_RECOVERY_*` (`include/web_auth.h`), tied only by a comment; a changed config default
(e.g. per-device credentials, Q-007) would drift. Done when: one config-owned definition (e.g.
`CONFIG_DEFAULT_PORTAL_USERNAME` in a config header) used by both. Also: when `web_server_init`
substitutes the recovery login it only logs an ERROR; it is not a fault in `/api/system`
(unreachable today because config never hands over empty credentials).

### ISS-039 · web, system · low · open
Leftovers from ISS-034. httpd's own request-header parsing (inside the framework, up to
`CONFIG_HTTPD_MAX_REQ_HDR_LEN` 1024 bytes at up to 5 s per receive) can still be stretched by
a client trickling header bytes; only a task-watchdog subscription of the httpd task would
catch it (a task blocked in `recv()` does not starve IDLE; consider in ISS-005).
`web_server_init` registers its routes on every call: a second call would add duplicate
endpoints (not done today). `ClosingAuthMiddleware::run` checks the credentials twice on a
refused request (harmless for basic auth).
Moved here from ISS-043: the httpd task has no liveness check; a hung web server (not only a
slow header) is never noticed. A periodic self-check by the monitor (e.g. the web server
records the time of its last served request and an idle-safe probe) is needed. The Arduino
event task (Wi-Fi events) has no liveness check either.

### ISS-040 · mqtt, network, system · medium · fixed (`fix/iss-040-link-state-getters`)
**A lost connection event is never corrected.** The supervisor (ADR 0011) learns "network
up" and "broker connected" only from events. `event_post` gives up after 500 ms when the
default loop queue is full (`src/event_service.cpp`); the mqtt module flips its "announced"
flag before posting (`src/mqtt_service.cpp` announce_*), and wifi ignores post results
(`src/wifi_service.cpp`). A lost MQTT_CONNECTED leaves publisher/subscriber down for the whole
session; a lost NETWORK_UP leaves MQTT down until the next Wi-Fi flap. Not a regression.
Done when: mqtt and network expose level + generation getters (connect counter set with
CONNECTED; GOT_IP counter, state set before posting, GOT_IP always left on DISCONNECTED), and
the supervisor builds its facts from them each pass (events only wake it); host-tested.
Fixed (ADR 0018): `mqtt_get_link()` and `wifi_get_link()` publish (level, generation) under
the module's spinlock before the event is posted; the supervisor reads both once per pass
(`supervisor_io_t.read_facts`), `system_supervisor_notify()` only wakes it, so a lost event
costs at most one tick (1 s). A failed post logs a WARN. Verified: host tests
(`test_mqtt_link`, `test_wifi_link` incl. an exhaustive UP/DOWN-vs-GOT_IP check,
`test_system_supervisor` lost-event, missed-pair and torn-snapshot cases,
`test_system_fault_drop`), both firmware builds, a review. **Not verified on hardware**:
`hardware-test` test 31 (fault build `fault drop-event ...`), and that normal flaps still
behave (tests 3, 4, 30); while there, check `fault status` "console stack min free" (the new
command adds an 80 B buffer on the 3 KB console task).

### ISS-041 · network, modbus, mqtt, acquisition · low · open
Leftovers from ISS-006.
- `http_client_service` still has its own task (`portMAX_DELAY` receive, flag-only stop,
  2 s `vTaskDelay` retries); convert to `system_task` when it is wired in (Q-005, ISS-023).
- ~~`protocol_dispatcher_stop` calls `vTaskDelete`~~: fixed in `fix/iss-005-watchdog-safe-mode`
  (dispatcher on `system_task`, bounded stop, 10 s watchdog).
- ~~Wi-Fi state machine~~: fixed with ISS-044 (ADR 0017). Former text: with `autoReconnect=false` a DISCONNECTED in
  CONNECTING/CONNECTED does nothing (intended: the owner decided that auto-reconnect off means
  no reconnect, ADR 0014) but in GOT_IP posts DOWN and stays GOT_IP (a state bug); a failed
  `xTimerReset` leaves the state unchanged with no retry; GOT_IP in RETRY_WAIT is dropped and
  RETRY_TIMEOUT with a live link goes to CONNECTED without NETWORK_UP.
- MQTT: `forceStop()` hides its result, so the client is stopped twice (1.1 s, one console
  error line); `mqtt_msg_t` (~650 B) on task stacks; INFO log per publish;
  `tag_get_at()` not NULL-checked in the subscriber; the 23 s stop budget does not cover a slow
  TCP connect plus a full CONNACK wait, nor DNS beyond 5 s or a connect that succeeds during
  the stop (~27 s; retryable timeout); `PUBLISHER_STOP_TIMEOUT_MS` (2 s) is just below the
  publisher's worst gap plus its exit line (`src/publisher.cpp`). Since ISS-040 the mqtt task cleanup's
  DISCONNECTED post (up to 500 ms on a full queue) plus its WARN line also eat into the 2 s
  margin of `MQTT_STOP_TIMEOUT_MS` (not a hang: the stop is retried).
- Acquisition: the stop-bound comment overstates the margin (two 500 ms waits can add up);
  first scan waits a full interval after boot; `scanIntervalMs` < 500 ms is not honoured.
- ~~`wifi_is_connected()` has no callers and can lie~~: removed with ISS-040.

### ISS-042 · system, config, web, network · high · fixed (`fix/iss-042-defaults-boot`)
**Safe mode cannot stop a crash loop inside a recovery step.** Safe mode (ADR 0012) skips only
the FIELD boot steps; config load, the web server, the hotspot and the Wi-Fi station still run.
A file or input that crashes one of them (e.g. a config parse crash after a hand edit or an
OTA) keeps the gateway restarting at boot rate with the portal unreachable; the crash streak
just grows. Options: (a) after N crashes in safe mode, ignore the config files and boot with
built-in defaults (portal login `admin`/`admin`, files untouched, a portal save fixes them);
(b) skip "wifi start" in safe mode and keep only the hotspot; (c) accept it. Also: a crash
before the "health record" step (logger init, before `setup()`) is not counted.
Decided (Q-012 → ADR 0022): option (a), from a crash streak of 5 boot in safe mode on
built-in defaults without reading the files.
Done when: a crash injected into config load ends in a reachable portal on defaults within
about 5 boots, the portal says why, and a portal save repairs it.
Fixed (ADR 0022): health record decides a defaults boot (streak >= 5 with the crash in safe
mode, kept in RTC mirror and NVS; leaving it except by brownout lowers the streak to 3; a
FIELD-only crash never reaches defaults); config reads no file and never formats on that boot,
hotspot only, recovery login, a save keeps the unread file as `<file>.crashed`; `/api/system`
`health.safeMode.configDefaults`, portal banner, save confirmation and a stale-mode guard. Fault build: `fault crash-config on|off`. Host-tested (decision matrix,
persistence incl. power loss, no file access). Not covered: a crash in the LittleFS mount or
before "health record", a crash not caused by the files. **Not verified on hardware**
(`hardware-test` test 34).

### ISS-043 · acquisition, modbus, mqtt, web · high · fixed (`fix/iss-043-stale-values`)
**Library tasks are not watched; stale values stay valid.** The eModbus worker, the esp-mqtt
task, the httpd task and the Arduino event task have no watchdog (a task blocked on a socket
or lock does not starve an idle task). If the eModbus worker hangs, no response or error
arrives, acquisition and the publisher keep beating, and every tag keeps its last good value
marked valid, published forever (`src/acquisition.cpp`, `src/modbus_service.cpp`). An
esp-mqtt task stuck while reconnecting is not noticed either (mqtt_task only calls it while
connected). A dead slave is fine (eModbus reports a timeout). Done when: acquisition counts
accepted requests against responses and restarts (through `system_restart`) after K scans
without any; tags older than N × scan interval are marked invalid; the supervisor acts on
"network up, broker not connected for M minutes"; an httpd liveness check (ISS-039).
Same effect: when a read request cannot be sent (refused function code, Modbus lock timeout,
eModbus queue full), `dispatch_request()` (`src/protocol_dispatcher.cpp`) only logs it
(unthrottled, on top of the module's own line) and never tells acquisition, so the tag keeps
its last state; a failed dispatch should post a failure response.
Fixed (ADR 0014): max value age in acquisition (`src/acquisition_age.cpp`), failure response
for reads that fail in the dispatcher, eModbus worker liveness check (`src/modbus_liveness.cpp`,
restart "health_watchdog (modbus)"), supervisor restarts MQTT after 5 min without broker when
auto-reconnect is on. The httpd part moved to ISS-039. Verified: host tests, firmware build,
review. **Not verified on hardware** (`hardware-test` tests 22-24). Left: values stay valid if
acquisition is ever stopped at runtime (not done today); a reply that waited in a long eModbus
backlog gets a fresh timestamp (ISS-010); no counter of MQTT restarts in `/api/system`.

### ISS-044 · network · medium · fixed (`fix/iss-044-wifi-state-machine`)
**`WiFi.begin()` result ignored: the station may never retry.** `src/wifi_service.cpp`
(START and RETRY_TIMEOUT paths) moves to CONNECTING whatever `WiFi.begin()` returns. If it
fails at once (empty or over-long SSID accepted at boot from a hand-edited file, a
`esp_wifi_set_config` / `esp_wifi_connect` error), no STA event arrives and the station
never retries until a reboot; the watchdog cannot see it (the task keeps beating). Done
when: a failed begin schedules the normal retry, and an empty SSID at boot disables the
station with a config fault instead of trying.
Fixed (ADR 0017): pure station state machine (`src/wifi_fsm.cpp`, 71 tests) with begin-result
decision, 30 s connect limit, retry deadline, link check; config faults for an empty SSID and
short passwords; `/api/system` `wifiStationDisabled`. **Not verified on hardware**
(`hardware-test` tests 26-30).

### ISS-045 · web · medium · open
**Tags page adds its listeners on every visit.** `portal/src/pages/tags.js` `init()` adds the
upload-zone, file-input and upload-button listeners each time the page is opened
(`router.js` calls `init()` on every navigation): after N visits one click runs N handlers
(N confirm dialogs, up to N uploads; the firmware answers the extra ones with 409/503). An
accepted tag upload also does not call `markRebootPending()` (`portal/src/utils/reboot.js`),
and the topbar and dashboard poll `/api/system` separately. Done when: listeners are added
once and the upload marks the reboot pending.
Also: `navigate()` (`portal/src/utils/router.js`) refills a page from the loaded configuration on
every visit, so unsaved edits are lost when the user switches pages and comes back.

Also (found with ISS-042): if `GET /api/config` fails when the page loads, the forms stay empty
and Save is still possible; a successful tag upload does not call `markRebootPending()`, so a
poll can briefly show the "reload the page" banner before the page reloads.
### ISS-046 · system, modbus, acquisition · low · open
Hot-path logging and leftovers found during ISS-005.
- Log floods: `system_service_read_request` (`src/system_service.cpp`) WARNs "Unknown system
  tag" once per scan per system tag; a CAN tag logs INFO "Dispatching CAN request" every scan
  (`src/protocol_dispatcher.cpp`); acquisition logs ERROR for every failed read and failed
  dispatch with no rate limit (`src/acquisition.cpp`); `tag_runtime_get*` log ERROR per call
  when not initialised.
- `on_modbus_data` / `on_modbus_error` run on the eModbus worker but call `event_post` (up to
  500 ms) and log per error (firmware-conventions §3, related to ISS-010); `%u` for a
  `uint32_t` token.
- The log rate limiter `tag_runtime_limit` (acquisition) is also used by `modbus_service`:
  move it to a system helper. The Modbus mutex adds nothing (`addRequest` is thread-safe and
  the dispatcher is its only caller).
- `tag_runtime_init` sets `gInitialized` twice and frees a NULL pointer on a mutex failure.
- `loopTaskHandle` in the Arduino core dangles after `loop()` deletes the task: never call
  `enableLoopWDT()` / `disableLoopWDT()`.
- A second concurrent `system_restart()` caller parks forever; if it were the esp_timer task
  and a shutdown handler needed esp_timer, the RTC watchdog would reset after 5 s (counted as a
  crash). Unverified (`src/system_health.cpp` `restart_park()`).
- Deprecated ArduinoJson in `src/publisher.cpp` and `src/subscriber.cpp` (see ISS-025).
- Hardware test findings: the monitor's "Watchdog: ... no progress" Serial line is cut off by
  the "Restarting" line that follows (`src/system_monitor.cpp` restart path); the fault console
  wants the 15-character FreeRTOS task name (`protocol_dispat`) instead of the watch name
  (`src/system_fault_inject.cpp`), and its stack keeps under 1 KB free (3 KB stack).

### ISS-047 · system · critical · fixed (`fix/iss-047-restart-system-reset`)
**Planned restarts fail in the ROM and count as crashes.** Found in the ISS-005 hardware test:
`system_restart()` → `esp_restart()` → `rst:0xc (RTC_SW_CPU_RST)` → `Checksum failure ...
ets_main.c 329` in 3 of 5 restarts; the flash-boot RTC watchdog recovered the board and the
next boot saw `wdt`, a crash. Three planned reboots in a row could put a healthy gateway in
safe mode. Cause: IDF 4.4.7 `esp_restart()` leaves the MSPI in its tuned high-speed timing
before the CPU reset. Fixed (ADR 0013): MSPI switched to low speed before `esp_restart()`
(10/10 clean on the board, USB console kept; a digital system reset was tried and rejected
because it killed the USB serial console); a `wdt` reset with a planned note is classified
planned (`restartRecovered`). Left: `/api/system` does not show `restartRecovered` yet
(`src/web_status.cpp`); the panic path may still be recorded as `wdt` instead of `panic`.

### ISS-048 · modbus, acquisition · medium · fixed (`fix/iss-048-hold-last-value`)
**A flaky slave makes its tags flip between valid and invalid.** A slave that answers only every
other request (weak RS485 line, missing termination, busy slave, timeout too short) never reaches
3 failures in a row, so it stays UP (ADR 0015), and every single timeout marks the tag invalid at
once: the value is published on some cycles and missing on others. Owner decision (2026-12-09):
a temporary failure (no usable answer: timeout, CRC, broken frame; or a local problem: queue
full, lock timeout) keeps the last good value valid; the maximum age (ADR 0014) and the
slave-DOWN rule (ADR 0015) stay the upper bound. A final failure (exception reply, bad content
such as NaN, a request refused by configuration) still marks the tag invalid at once.
Done when: the alternating case keeps the tag valid with its last value, 3 timeouts in a row
still give DOWN and invalid, the age limit still applies, exceptions still invalidate at once;
host-tested.
Fixed (ADR 0016): failure kind in `protocol_response_t` (`src/modbus_health.cpp`, 19 tests),
hold rule in acquisition (`src/acquisition_result.cpp`, 15 tests). **Not verified on
hardware** (`hardware-test` test 25).

### ISS-049 · system · low · open
`event_post()` (`src/event_service.cpp`) logs `ERROR "Failed to post event (<esp_err>)"`
without the event base or id, and since ISS-040 every link poster logs its own WARN too, so
one lost event gives two lines and the ERROR alone does not say which event. Done when: the
ERROR names the event (base + id), or is dropped for posters that log themselves.


### ISS-050 · config · low · open
`tag_registry` cannot be host-tested: `include/tag_registry.h` includes `<Arduino.h>` without
needing it and `src/tag_registry.cpp` logs through `logger.h`. Done when: the registry builds
in `[env:native]` and `tag_find_by_id` / `tag_find_by_topic` have tests.

### ISS-051 · mqtt, modbus · medium · open
Leftovers from ISS-013. **Medium because of the first point:** PsychicMqttClient 0.2.1
multipart reassembly (`PsychicMqttClient.cpp` ~532-541) does not check `malloc(total+1)`: a
message of several MB on any subscribed topic copies into NULL and crashes; if it is retained,
the gateway crashes after every reboot until safe mode. Mitigation for the delivery: limit the
message size on each site's broker (README). Fix: patch or fork the library (check the size
against MQTT_MAX_PAYLOAD_LENGTH before allocating). Also: `modbus_write_request` logs "Write error: %02X - %s" (addRequest
refused) without the tag name, and an unsupported data type returns SYS_ERR_FAIL with no
line; PsychicMqttClient 0.2.1 multipart reassembly does not check `malloc` and leaks its
buffers on a disconnect mid-message (library, `PsychicMqttClient.cpp` ~532-541); single-part
payloads are copied onto the esp-mqtt task stack (~1 KB VLA, library); the written value in
the Modbus write log comes from a FIFO that assumes eModbus calls back once per request in
order (true for ModbusClientRTU 1.7.6; a mismatch shows "?", logging only); measure the
subscriber task stack high-water mark after the first command on hardware (decoder adds two
JsonDocuments); "Subscriber not running" WARN is per message during a stop.

### ISS-052 · network · medium · open
Units flashed before ISS-020 keep the old hotspot config (`Xpredict_Gateway` /
`ChangeMe123`) and the site Wi-Fi credentials in the Wi-Fi driver's NVS area (written on every
boot until ISS-020 moved `WiFi.persistent(false)`). The driver still loads them at init (NVS
is read even with RAM storage), but since the ISS-020 review the AP is started only after the
derived config is set, so the old hotspot no longer beacons; the stored site password stays in
flash. Done when: the first boot of the new firmware
clears the driver's stored Wi-Fi config once (`esp_wifi_restore()` or erasing the `nvs.net80211`
keys, with a one-time flag), host-tested where possible, checked on an upgraded board.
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
