---
name: hardware-test
description: Build, flash and test the gateway on a real ESP32-S3 board - PlatformIO upload commands, protecting the device config, capturing serial logs, a Modbus slave simulator and local MQTT broker setup, and the field-reliability test checklist. Use when asked to flash, test on hardware, or verify a release candidate.
---

# Hardware testing

Flashing changes a physical device that may be wired to real equipment. Always tell the
user what will be flashed to which port and get a yes first. Agents never flash on their own.

## Build and flash

```bash
pio run -e esp32-s3-relay-1ch                  # build firmware
pio device list                                # find the port (COMx on Windows)
pio run -e esp32-s3-relay-1ch -t upload --upload-port COMx
pio run -e esp32-s3-relay-1ch -t uploadfs --upload-port COMx    # LittleFS image
```

`uploadfs` **replaces the whole file system, including the device's configuration** with
`data/`. Before it, save the live config, e.g.
`curl -u <user>:<pass> http://<device-ip>/api/config -o config-backup.json`
(the tag list has no download endpoint yet; keep the uploaded file).
Remember `data/tag_config.json` must be a valid JSON array, not empty, or the device will
not boot past config loading (known bug until safe-boot lands).

On Windows `pio` may be at `~/.platformio/penv/Scripts/pio.exe`.

## Serial log

`pio device monitor -b 115200` is interactive. To capture for analysis, run it in the
background with a time limit and save to a file, or ask the user to paste the log. The log
format is `[LEVEL] [MODULE] message`. Look first for `ERROR`, `Initialization failed`,
`Guru Meditation`, `rst:` reasons and `Task watchdog`.

## Test bench

- **Modbus slave simulator** on the PC through a USB-RS485 adapter, e.g. `pymodbus`
  simulator or `diagslave`, configured with the same slave IDs/registers as the tag list.
  Lets you force timeouts (stop it), exceptions (wrong address) and odd word orders.
- **MQTT broker**: local Mosquitto; watch with `mosquitto_sub -v -t '#'`; send commands with
  `mosquitto_pub -t <topic> -m '{"value":1}'` (add `-r` to test retained-command handling).
- A switchable power supply (or a relay) for power-cut tests.

## Reliability checklist (release candidates)

| # | Test | Pass when |
|---|---|---|
| 1 | Cold boot with valid config | Portal reachable, STA connects, MQTT online status = 1 |
| 2 | Boot with empty / corrupt config files | Device still boots into setup hotspot + portal |
| 3 | Wi-Fi AP off for 5 min, then on | Reconnects without reboot; MQTT and publishing resume; no duplicate publishes |
| 4 | Broker down/up 10× quickly | One MQTT session, one publisher task, status topic correct each time |
| 5 | Unplug RS485 / stop simulator | Tags go invalid/quality bad; other slaves unaffected; recovers when restored |
| 6 | One slave dead, others alive | Scan cycle still within interval; no "network down" for the whole bus |
| 7 | Commands: valid, wrong type, out of range, retained | Only valid non-retained commands write; others rejected and logged |
| 8 | Config save from portal, power cut during save (×10) | Device always boots with old or new config, never a broken one |
| 9 | 24 h soak | `minFreeHeap` stable, no resets (`/api/system` uptime keeps growing) |
| 10 | OTA update and rollback (when implemented) | New version boots; a broken image rolls back |

Report each test with pass/fail, the evidence (log lines, MQTT capture) and the firmware
version from `/api/system`.
