# MQTT-Modbus IoT Gateway

[![CI](https://github.com/RahulKandaswamy/MQTT-Modbus-Gateway/actions/workflows/ci.yml/badge.svg?branch=develop)](https://github.com/RahulKandaswamy/MQTT-Modbus-Gateway/actions/workflows/ci.yml)

Firmware for an ESP32-S3 industrial gateway. It connects **Modbus RTU** devices on an RS485 bus
to an **MQTT** broker: it polls the devices, publishes their values, and writes commands
received over MQTT back to them. It is configured in the browser, through a web portal built
into the firmware.

The design goal is a unit that runs unattended for months and recovers from faults without
anyone connecting a USB cable.

**Built with:** C++ · ESP32-S3 (Arduino on ESP-IDF) · FreeRTOS · PlatformIO · eModbus ·
vanilla JS + Vite · Unity tests · GitHub Actions

**Status:** in development, working towards 0.2.0 on the `develop` branch. Unit tests and
firmware builds run in CI; testing on real hardware is still in progress
([status](docs/project/STATUS.md), [known issues](docs/project/ISSUES.md)).

## How it works

```mermaid
flowchart LR
  slaves["Modbus RTU devices"]
  broker["MQTT broker"]
  browser["Browser"]

  subgraph gateway["Gateway (ESP32-S3)"]
    acq["acquisition<br/>periodic scan"]
    disp["protocol_dispatcher<br/>request queue"]
    mb["modbus_service"]
    store[("tag_runtime<br/>latest values")]
    pub["publisher"]
    sub["subscriber<br/>checks commands"]
    mqtt["mqtt_service"]
    web["web portal<br/>+ REST API"]
    cfg[("LittleFS<br/>configuration")]
  end

  acq -- read --> disp
  sub -- write --> disp
  disp --> mb
  mb <-- RS485 --> slaves
  mb -- values --> store
  store --> pub --> mqtt
  mqtt -- commands --> sub
  mqtt <--> broker
  web <--> cfg
  web <-- HTTP --> browser
```

A **supervisor** task starts and stops the MQTT services as the network and broker come and go,
and a **monitor** checks that every service task is still making progress.

## Built for reliability

| What goes wrong | What the gateway does | Design |
|---|---|---|
| A task hangs | A watchdog per task restarts the gateway and records which task it was | [ADR 0012](docs/decisions/0012-watchdog-reset-record-safe-mode.md) |
| It keeps crashing | After 3 crashes in a row it boots in safe mode with the portal available; if it crashes there too, on built-in defaults | [ADR 0022](docs/decisions/0022-defaults-boot-after-crashes-in-safe-mode.md) |
| Power fails during a save | Configuration files are swapped in atomically and the last good copy is kept | [ADR 0008](docs/decisions/0008-configuration-persistence.md) |
| A network event is lost | The supervisor reads the real link state every second, so events only speed it up | [ADR 0018](docs/decisions/0018-link-facts-from-module-getters.md) |
| A Modbus device stops answering | Health is tracked per device; the last value is held for a limited time, then expires | [ADR 0015](docs/decisions/0015-modbus-health-per-slave.md), [0016](docs/decisions/0016-hold-last-value-on-temporary-failures.md) |
| An old command arrives after a reconnect | Retained and queued commands are ignored by default, so equipment never acts on a stale command | [ADR 0019](docs/decisions/0019-old-commands-ignored-after-reconnect.md) |
| A command value is wrong | Wrong types and out-of-range values are rejected, never wrapped or cut off | [ADR 0019](docs/decisions/0019-old-commands-ignored-after-reconnect.md) |

## Testing

- **Unit tests on the PC:** decision logic (Modbus decoding, state machines, config parsing,
  command checks, crash handling) is kept free of hardware code, so 1,400+ tests run without
  a board: `pio test -e native`.
- **CI** runs the tests, builds the firmware and checks the portal build on every push to
  `develop`.
- **Hardware:** a separate fault-injection firmware hangs tasks, crashes boots and drops events on
  purpose, to check recovery on a real board
  ([checklist](.claude/skills/hardware-test/SKILL.md)).

## Where to look first

- [docs/architecture/event-handling.md](docs/architecture/event-handling.md): how the gateway
  reacts when Wi-Fi or the broker comes and goes, step by step
- [docs/decisions/](docs/decisions/README.md): the design decisions and the reasons behind them
- [src/system_supervisor_plan.cpp](src/system_supervisor_plan.cpp) and
  [src/wifi_fsm.cpp](src/wifi_fsm.cpp): decision logic without hardware code
- [CHANGELOG.md](CHANGELOG.md): what changed since v0.1.0

The rest of this file is the reference: hardware, building, configuration and the REST API.

## Hardware

| Item | Value |
|---|---|
| MCU board | Waveshare ESP32-S3R8 (16 MB flash, 8 MB octal PSRAM) |
| Modbus RS485 | `Serial1`, RX/TX pins from config (default RX 18, TX 17), DE/RE on GPIO 21 |
| Setup hotspot | SSID `Xpredict_Gateway_XXXX` (last 4 hex digits of the factory MAC), a password per unit (see "Setup hotspot credentials"), portal at http://192.168.4.1 |
| Portal login | from `portal` in `system_config.json` (shipped: `admin` / `change-me`). If that file is missing or unreadable, or its portal username or password is empty, the built-in recovery login `admin` / `admin` applies. Change both before deployment. |

## Repository layout

| Path | Contents |
|---|---|
| `src/`, `include/` | Firmware modules (one `.cpp`/`.h` pair per service) |
| `data/` | LittleFS image: `system_config.json`, `tag_config.json` (configuration only) |
| `portal/` | Web portal sources (Vite, vanilla JS). Builds into `portal/build/index.html`, which the firmware build embeds (ADR 0006) |
| `test/` | Host-side unit tests (`pio test -e native`) |
| `.github/workflows/ci.yml` | CI: unit tests, firmware + LittleFS build, portal build check |

## Prerequisites

- [PlatformIO Core](https://docs.platformio.org/en/latest/core/installation/index.html) (or the VS Code extension)
- Node.js 20+ (only to change the web portal)
- A host C/C++ compiler (gcc/g++, or MinGW on Windows) for unit tests
- The hotspot key in `secrets/hotspot_key.txt` (firmware builds fail without it, see below)

## Build and flash

```bash
pio run                      # build firmware (includes the web portal)
pio run -t upload            # flash firmware over USB
pio run -t uploadfs          # flash LittleFS (configuration files only)
pio device monitor           # serial log at 115200 baud
```

The web portal is part of the firmware, so `upload` alone gives a working portal; a new
board formats its empty filesystem on first boot and starts with default settings.
`uploadfs` is only needed to load a prepared configuration, and it **overwrites the device
configuration** with the files in `data/`. Firmware older than the built-in portal served
the page from LittleFS: do not combine an older firmware with a newer `littlefs.bin`.

### Setup hotspot credentials (ADR 0020)

Every unit opens its own setup hotspot: SSID `Xpredict_Gateway_` plus the last 4 hex digits of
its factory MAC, and a password derived from that MAC and a secret key built into the
firmware. The same firmware file is flashed to every unit; nothing is set by hand.

- **The key:** `secrets/hotspot_key.txt` (64 hex characters, gitignored, never committed).
  Create it once with `python scripts/new_hotspot_key.py` and **back it up outside the
  repository**. Every build PC needs the same file (or `GATEWAY_HOTSPOT_KEY_HEX`); a different
  key gives different passwords. Without a key the firmware build stops.
- **At installation:** open the serial monitor after flashing. The unit prints
  `Setup hotspot SSID 'Xpredict_Gateway_XXXX', factory MAC AA:BB:CC:DD:EE:FF, key fingerprint
  XXXXXXXX` and
  `Setup hotspot password: XXXX-XXXX-XXXX` (USB serial only). Put both on a label or the
  installation sheet.
- **Lost label:** `python scripts/hotspot_password.py AA:BB:CC:DD:EE:FF` prints the SSID and
  password again from the MAC (needs the key file).
- **Key fingerprint:** `pio run`, `hotspot_password.py` and the boot log all print it. If a
  unit's fingerprint differs from yours, it was built with another key.
- If the factory MAC cannot be read or the hotspot fails to start, the unit runs without a
  hotspot (never a fallback or open one) and logs an ERROR; the portal stays reachable on the site network if Wi-Fi is configured.

## Web portal

```bash
cd portal
npm ci
npm run dev       # local dev server; /api is proxied to GATEWAY_URL (default http://192.168.4.1)
npm run build     # writes portal/build/index.html
```

To develop pages against a real device without flashing, point the dev server at it
(PowerShell):

```powershell
$env:GATEWAY_URL = "http://192.168.4.1"; npm run dev
```

Commit the rebuilt `portal/build/index.html` together with the portal source changes; CI fails
if it is stale. The next `pio run` embeds it (compressed) into the firmware; Node.js is not
needed to build the firmware.

## Unit tests

```bash
pio test -e native
```

Only hardware-independent code is compiled for the `native` environment (see
`build_src_filter` in `platformio.ini`). Keep such code free of Arduino/ESP-IDF headers,
for example by depending on `include/tag_types.h` rather than `tag_registry.h`.

## Configuration

`data/system_config.json` holds Wi-Fi, MQTT, Modbus serial, scan/publish intervals
and portal credentials. `data/tag_config.json` is the tag list. Each tag looks like:

```json
{
  "tagId": 2,
  "name": "MODE-YT",
  "unit": "Status",
  "topic": "XP/TW-01/MODE-YT-100",
  "topicType": "PUBLISH",
  "source": "MODBUS",
  "access": "READ_ONLY",
  "dataType": "TAG_BOOL",
  "modbus": { "slaveId": 2, "address": 12, "quantity": 1, "functionCode": 1, "wordOrder": "WORD_CDAB" }
}
```

Supported values: `topicType` PUBLISH | SUBSCRIBE; `access` READ_ONLY | WRITE_ONLY | READ_WRITE;
`dataType` TAG_BOOL | TAG_UINT16 | TAG_INT16 | TAG_UINT32 | TAG_INT32 | TAG_FLOAT32 | TAG_STRING;
`wordOrder` WORD_ABCD | WORD_CDAB (BADC/DCBA are parsed but not yet decoded correctly).
`modbus.serialConfig` in `system_config.json`: SERIAL_8N1 | SERIAL_8N2 | SERIAL_8E1 | SERIAL_8O1.

### Tag rules

A tag is loaded only if it is valid; otherwise it is skipped and the reason is reported
(see below). Required: `tagId` (unique integer, 0..2147483647; the top bit is reserved), `dataType`, a non-empty
`topic` (unique among tags, case-sensitive, at most 127 bytes, no `+` or `#`; a later tag with the same topic is skipped), and for `source` MODBUS a `modbus` object with `slaveId` 1..247 (default 1),
`address` 0..65535 and `functionCode` 0..255. `quantity` defaults from the data type
(1 for BOOL/UINT16/INT16/STRING, 2 for UINT32/INT32/FLOAT32); an explicit value must match
the type. Unknown `topicType`, `access`, `source` or `wordOrder` values fall back to the
defaults above and are reported.

`acceptRetained` (optional, `true` | `false`, default `false`): a write command the broker
delivers with the MQTT retain flag is ignored unless this is `true` (ADR 0019). Use it only on
command tags (`topicType` SUBSCRIBE, `access` WRITE_ONLY) whose sender relies on retained
commands; such a tag gets the retained value written again after every broker reconnect. A
non-boolean value (`"true"`, `1`) makes the tag invalid.

### Write commands over MQTT

A command is `{"value":<v>}` on a SUBSCRIBE / WRITE_ONLY tag's topic. Before anything is
written to the slave the gateway checks it (ADR 0019): retained commands are ignored (see
`acceptRetained`), commands sent while the gateway was offline are never applied (the MQTT
connection is always a clean session; `mqtt.cleanSession` is ignored), and the value must
match the tag type: BOOL `true`/`false` or `0`/`1`; integer types an integer in range (`5.0`
is accepted as 5, `5.5` and `70000` for UINT16 are rejected); FLOAT32 a finite number in float
range. Strings, `null`, duplicate `"value"` keys and payloads over 511 bytes are rejected.
Every ignored or rejected command logs one WARN with the tag, the reason and the topic (at
most 3 per tag per 10 s; the rest is counted and reported on the next line or as a summary).
The result of a write logs "Write <value> to <tag> confirmed by slave N" or "Write <value> to
<tag> failed: ..." (at most 5 per tag per second; a failure is never the silent last line). A
failed write does not change the tag's read value. There is no acknowledgement over MQTT yet
(Q-003).

**Broker setting for every site:** limit the MQTT message size on the broker (Mosquitto:
`message_size_limit 4096` in `mosquitto.conf`). The MQTT library in the firmware does not check
its memory allocation for very large messages (ISS-051): a message of several MB on a command
topic can crash the gateway, and a retained one would crash it after every reboot.

### When configuration is missing or invalid

The gateway always boots to the setup hotspot and portal. If `system_config.json` or
`tag_config.json` is missing, empty, corrupt or oversized, the last good copy
(`<file>.bak`, kept by every save) is loaded instead; without a usable backup, built-in
defaults are used for the system file (including the recovery portal login above) and 0 tags
for the tag file. Single invalid fields fall back to their default; single invalid tags are
skipped. Field services (Modbus, MQTT, ...) that fail to start are recorded and do not stop
the portal.

Every such problem is listed in `GET /api/system` and shown as a banner on the portal
dashboard:

```json
"config": { "ok": false, "fsMounted": true, "system": "file", "tags": "file",
            "fsFormatted": false, "systemFromBackup": false, "tagsFromBackup": false,
            "tagsLoaded": 11, "tagsSkipped": 1, "faultTotal": 1,
            "faults": ["tag[3]: unknown dataType, skipped"] },
"boot":   { "complete": true, "degraded": false, "recoveryFailed": false,
            "faultTotal": 0, "faults": [] }
```

`boot.faults` entries are `{ "step", "status", "error", "skipped" }`.

If the LittleFS partition cannot be mounted, the gateway retries once after 100 ms. It
formats the partition only if it is unreadable (corrupt), never on other errors such as a
missing partition or low memory. A formatted partition loses both config files and their
backups; this is reported as `config.fsFormatted: true` and the fault "LittleFS unreadable,
formatted (config lost)", and the dashboard says so. A blank partition (new board, firmware
flashed without `uploadfs`) is formatted with the fault "LittleFS empty, formatted (first
boot)" and `fsFormatted: false`, since nothing was lost. The portal itself is part of the
firmware and is never affected.

### Watchdog, crash loops and safe mode

Every service task has its own software watchdog (ADR 0012): a task that stops making
progress for longer than its budget (10–90 s, per task) restarts the gateway, and the restart
names the task. A task spinning on either CPU core, or a hung monitor, is caught by the
hardware task watchdog (10 s).

Each boot records why the previous run ended (`crash`, `planned`, `power`, `brownout`,
`other`). After **3 crashes in a row** without 10 minutes of normal running in between, the
gateway boots in **safe mode**: setup hotspot, Wi-Fi and the portal only; Modbus, MQTT and
acquisition are not started. The dashboard shows a banner with the reason. Safe mode ends
by itself after 60 minutes (one normal attempt), or with **Restart normally** on the
dashboard; a portal save, the Reboot button and a power cycle also give one normal attempt.
If that attempt crashes again before it has run 10 minutes, the next boot is safe mode again.

If the gateway **keeps crashing in safe mode too** (5 crashes in a row, the last one in safe
mode, e.g. because a configuration file crashes the parser), it boots in safe mode **on
built-in defaults** (ADR 0022). A crash that only happens in normal mode (Modbus, MQTT) never
leads there: the unit stays in safe mode with its files. On a defaults boot the configuration files are not read at all (and never formatted), the Wi-Fi station is
off (setup hotspot only), the portal login is the recovery login `admin` / `admin`, and there
are 0 tags. The dashboard shows "Running on built-in defaults" and every settings page "Showing
built-in defaults, not your saved values". **The pages show defaults, not your saved values:
saving replaces the saved configuration with what is on screen** (the portal asks first), so
re-enter the real Wi-Fi, MQTT and Modbus settings (the defaults contain placeholders such as
broker `www.abcd.com`) and set your own portal login on the Security page (otherwise
`admin` / `admin` stays the login). Each save and each tag upload restarts the gateway right
away; if you do not know which file crashed it, fix the settings first. The file that was in
use is kept as `<file>.crashed` (never loaded; recoverable over USB only), the older `.bak`
stays. A portal page loaded in one mode refuses to save after the gateway restarted in the
other mode ("Reload the page before saving"). Any restart that is not a crash (the save, the 60-minute retry, **Restart
normally**, a power cycle; not a brownout) tries the saved files again with the crash count set
back to 3: the next crash gives safe mode with the files, the one after that defaults again.

`GET /api/system` adds (existing fields unchanged):

```json
"boot":     { ..., "safeMode": true, "notRunTotal": 9 },
"health":   { "initialized": true, "resetReason": "software", "resetClass": "crash",
              "restartNote": { "cause": "health_watchdog", "detail": "acquisition", "uptimeS": 95 },
              "bootCount": 20, "crashCount": 3, "brownoutCount": 1, "crashStreak": 3,
              "lastCrash": { "reason": "software", "cause": "health_watchdog", "detail": "acquisition",
                             "description": "task watchdog (acquisition)", "uptimeS": 95, "boot": 19 },
              "safeMode": { "active": true, "reason": "3 crashes in a row, last: task watchdog (acquisition)",
                            "retryInS": 3540, "configDefaults": false, "configDefaultsReason": "",
                            "streakLowered": false },
              "stable": false, "storageOk": true, "recordReset": false },
"watchdog": { "running": true, "hwWdtOk": true, "hwWdtTimeoutS": 10, "idle1Watched": true,
              "watchCount": 7, "stackMinFreeBytes": 2412 },
"logDropped": 0
```

`safeMode.configDefaults` is true on a defaults boot (`configDefaultsReason` e.g. "5 crashes in a
row, also in safe mode: configuration files ignored, built-in defaults"); `streakLowered` is true
on the first boot after a defaults boot. `restartNote` is present only when the previous run left one (`cause` `none` is the uptime
breadcrumb a crash leaves), `lastCrash` only when `crashCount > 0`, `storageErr` only when
`storageOk` is false; before the record is read `health` is `{"initialized":false}`. Restart
causes: `planned` (detail `web config`, `web tags`, `web reboot`), `user_normal_boot`
(`web normal boot`), `safe_mode_retry`, `health_watchdog` (the task), `boot_oom` (the boot step).

`POST /api/system/normal-boot` (login required, no body) answers `202` and restarts normally
when safe mode is active, `409` when it is not (use `POST /api/reboot`), and `503` when a
reboot is already pending.

### Saving configuration

`POST /api/config` (system settings, JSON body, max 16 KB) and `POST /api/upload-tags`
(tag file, max 256 KB) save safely: the content is written to `<file>.tmp`, read back and
validated, the current file is kept as `<file>.bak`, and only then is the new file swapped
in. A power cut at any point leaves the old or the new complete file. Saves are strict: any
problem rejects the whole save and nothing changes (boot loading stays tolerant). A system
save must contain all six sections and a non-empty `wifi.ssid`, `mqtt.broker`,
`portal.username` and `portal.password`, plus `mqtt.port`. `wifi.password` must be empty (open
network) or 8-64 characters, and `wifi.reconnectTimeoutMs` at least 1000. An empty `wifi.ssid`
in a hand-edited file leaves the Wi-Fi station off (hotspot and portal only) and shows a fault.

| Reply | Meaning | Reboot |
|---|---|---|
| `200 {"status":"ok","rebooting":true}` | saved; applied after the reboot (~1.5 s) | yes |
| `400 {"status":"error","faults":[...],"faultTotal":n}` | content rejected, with the reasons | no |
| `409` | another save or upload is in progress, or the upload expired | no |
| `408` | the request body did not arrive in time (client stalled or too slow) | no |
| `413` | request too large | no |
| `415` | multipart upload (send the file as the raw body, see below) | no |
| `500` | storage failure, with the reason | no |
| `503` | not enough memory (`Retry-After: 5`), or the device is already rebooting | no |

`/api/upload-tags` takes the file as the raw request body, as the portal sends it:
`curl --data-binary @tag_config.json -H "Content-Type: application/json" http://<gateway>/api/upload-tags`.
`multipart/form-data` (`curl -F`) is refused with `415` (ADR 0009). A client that closes the
connection, stays silent for about 15 s, or takes more than 60 s to send a body is cut off,
so the web server stays available (ISS-034). `GET /api/config`
returns the configuration the device is running, in the `system_config.json` layout (values
that fell back to defaults show the default; it works even when no file exists). Passwords
are included (ISS-017).

## Dependencies

All versions are pinned in `platformio.ini` (platform, git tag or commit for each library).
Upgrade them deliberately in a dedicated commit and let CI confirm the build.

## Versioning and releases

Releases follow Semantic Versioning (`vMAJOR.MINOR.PATCH` tags on `main`) with a simplified
Git Flow branching model (`main`, `develop`, `feature/`, `fix/`, `release/`, `hotfix/`).
See [docs/VERSIONING.md](docs/VERSIONING.md) for the rules and the release process.
