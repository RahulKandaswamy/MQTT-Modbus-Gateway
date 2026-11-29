# MQTT-Modbus IoT Gateway

Firmware for an ESP32-S3 industrial gateway that polls **Modbus RTU** devices over RS485,
publishes tag values to an **MQTT** broker, accepts write commands over MQTT, and is
configured through a built-in **web portal**.

```
RS485 Modbus RTU slaves
   ↑ read / ↓ write
modbus_service ← protocol_dispatcher ← acquisition   (periodic scan of all readable tags)
       │                              ← subscriber    (MQTT command → Modbus write)
       ↓
  tag_runtime (latest value of every tag)
       ├→ publisher → mqtt_service → broker
       └→ web_server (REST API) ← portal (single-file SPA served from LittleFS)
```

## Hardware

| Item | Value |
|---|---|
| MCU board | Waveshare ESP32-S3R8 (16 MB flash, 8 MB octal PSRAM) |
| Modbus RS485 | `Serial1`, RX/TX pins from config (default RX 18, TX 17), DE/RE on GPIO 21 |
| Setup hotspot | SSID `Xpredict_Gateway`, portal at http://192.168.4.1 |
| Portal login | from `portal` in `system_config.json` (shipped: `admin` / `change-me`). If that file is missing or unreadable, the built-in recovery login `admin` / `admin` applies. Change both before deployment. |

## Repository layout

| Path | Contents |
|---|---|
| `src/`, `include/` | Firmware modules (one `.cpp`/`.h` pair per service) |
| `data/` | LittleFS image: `system_config.json`, `tag_config.json`, built `index.html` |
| `portal/` | Web portal sources (Vite, vanilla JS). Builds into `data/index.html` |
| `test/` | Host-side unit tests (`pio test -e native`) |
| `.github/workflows/ci.yml` | CI: unit tests, firmware + LittleFS build, portal build check |

## Prerequisites

- [PlatformIO Core](https://docs.platformio.org/en/latest/core/installation/index.html) (or the VS Code extension)
- Node.js 20+ (only to change the web portal)
- A host C/C++ compiler (gcc/g++, or MinGW on Windows) for unit tests

## Build and flash

```bash
pio run                      # build firmware
pio run -t upload            # flash firmware over USB
pio run -t uploadfs          # flash LittleFS (config files + portal)
pio device monitor           # serial log at 115200 baud
```

Flashing LittleFS **overwrites the device configuration** with the files in `data/`.

## Web portal

```bash
cd portal
npm ci
npm run dev       # local dev server (API calls need a device or a mock)
npm run build     # writes ../data/index.html
```

Commit the rebuilt `data/index.html` together with portal source changes; CI fails if it is stale.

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

### Tag rules

A tag is loaded only if it is valid; otherwise it is skipped and the reason is reported
(see below). Required: `tagId` (unique integer, 0..4294967295), `dataType`, a non-empty
`topic`, and for `source` MODBUS a `modbus` object with `slaveId` 1..247 (default 1),
`address` 0..65535 and `functionCode` 0..255. `quantity` defaults from the data type
(1 for BOOL/UINT16/INT16/STRING, 2 for UINT32/INT32/FLOAT32); an explicit value must match
the type. Unknown `topicType`, `access`, `source` or `wordOrder` values fall back to the
defaults above and are reported.

### When configuration is missing or invalid

The gateway always boots to the setup hotspot and portal. A missing, empty, corrupt or
oversized `system_config.json` means built-in defaults are used (including the recovery
portal login above); single invalid fields fall back to their default. A problem with
`tag_config.json` means 0 tags or skipped tags. Field services (Modbus, MQTT, ...) that fail
to start are recorded and do not stop the portal.

Every such problem is listed in `GET /api/system` and shown as a banner on the portal
dashboard:

```json
"config": { "ok": false, "fsMounted": true, "system": "file", "tags": "file",
            "tagsLoaded": 11, "tagsSkipped": 1, "faultTotal": 1,
            "faults": ["tag[3]: unknown dataType, skipped"] },
"boot":   { "complete": true, "degraded": false, "recoveryFailed": false,
            "faultTotal": 0, "faults": [] }
```

`boot.faults` entries are `{ "step", "status", "error", "skipped" }`. Known limit: if the
LittleFS partition itself is corrupt it is reformatted at boot, which also erases the portal
page (ISS-029).

## Dependencies

All versions are pinned in `platformio.ini` (platform, git tag or commit for each library).
Upgrade them deliberately in a dedicated commit and let CI confirm the build.

## Versioning and releases

Releases follow Semantic Versioning (`vMAJOR.MINOR.PATCH` tags on `main`) with a simplified
Git Flow branching model (`main`, `develop`, `feature/`, `fix/`, `release/`, `hotfix/`).
See [docs/VERSIONING.md](docs/VERSIONING.md) for the rules and the release process.
