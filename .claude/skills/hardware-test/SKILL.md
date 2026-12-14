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
`data/` (configuration only; the portal is part of the firmware, ADR 0006). Before it, save
the live config, e.g.
`curl -u <user>:<pass> http://<device-ip>/api/config -o config-backup.json`
(the tag list has no download endpoint yet; keep the uploaded file).
To flash a test set of config files without touching `data/`, set `PLATFORMIO_DATA_DIR` to
a folder outside the repo before `uploadfs`, and unset it afterwards.

LittleFS partition (default_16MB.csv): label `spiffs`, offset `0xC90000`, size `0x360000`.
With esptool (`~/.platformio/packages/tool-esptoolpy/esptool.py`, chip esp32s3):
- blank it (factory-new state): `erase_region 0xC90000 0x360000`
- corrupt it: `write_flash 0xC90000 random-16k.bin` (16 KB of random bytes)

On Windows `pio` may be at `~/.platformio/penv/Scripts/pio.exe`.

### Fault-injection build (watchdog and safe-mode tests only)

`pio run -e esp32-s3-relay-1ch-faultinject -t upload` flashes a test firmware with a serial
console (115200, type a line and Enter). It never goes to production: flash the normal env
afterwards. Timings are shortened: stable after 60 s (clears the crash streak), safe-mode
retry after 120 s. Commands: `fault help`, `fault status` (reset record, safe mode, watched
tasks and budgets), `fault hang <task>` (suspends it: its watchdog must fire; `monitor` → the
hardware TWDT must fire), `fault spin <0|1>` (busy loop on that core → TWDT), `fault panic`
(abort), `fault restart` (planned restart). Compare `fault status` with `GET /api/system`
(`health`, `watchdog`).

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
| 5 | Unplug RS485 / stop simulator | All tags invalid; one DOWN line per slave and one "all Modbus slaves down" event; recovers when restored |
| 6 | One slave dead, others alive | Live slave's tags stay valid and fresh; one "Slave N DOWN after 3 no-answer" line, dead slave's tags invalid within ~0.5 s, probes at 10, 20, 40 s ... 5 min; no "network down" for the whole bus; "Slave N UP again" when restored |
| 7 | Commands: valid, wrong type, out of range, retained | Only valid non-retained commands write; others rejected and logged |
| 8 | Config save from portal, power cut during save (×10) | Device always boots with old or new config, never a broken one |
| 9 | 24 h soak | `minFreeHeap` stable, no resets (`/api/system` uptime keeps growing) |
| 10 | OTA update and rollback (when implemented) | New version boots; a broken image rolls back |
| 11 | LittleFS blank (erase_region) | Boots, portal loads, defaults; fault "LittleFS empty, formatted (first boot)", `fsFormatted: false` |
| 12 | LittleFS corrupt (random bytes) | Boots, portal loads, settings form loads; `fsFormatted: true`, "formatted (config lost)" banner; a portal save works afterwards |
| 13 | Upgrade from firmware that served the portal from LittleFS | Old config kept, portal loads, `/index.html` removed (INFO log) |
| 14 | Fault build: `fault hang <task>` for acquisition, publisher, subscriber, mqtt_task, wifi, supervisor, protocol_dispatcher | WARN at half the budget, restart within budget + 1 s with "health_watchdog (<task>)"; next boot `resetClass` crash, `lastCrash.detail` = task |
| 15 | Fault build: `fault hang monitor`, `fault spin 0`, `fault spin 1` | Hardware TWDT panic within ~10 s; next boot class crash (reason task_wdt or panic) |
| 16 | Fault build: `fault panic` ×3, each within 60 s of boot | Third boot in safe mode: banner with reason and retry countdown, portal on hotspot and LAN, no Modbus/MQTT; `crashStreak` 3 |
| 17 | Fault build: safe mode, wait 120 s; then once crash again within 60 s, once let it run 60 s | Normal attempt (`safe_mode_retry`); a crash goes straight back to safe mode; 60 s running logs "Stable ... cleared", streak 0 |
| 18 | Safe mode: "Restart normally" on the dashboard; portal save; power cycle | Each gives one normal boot (class planned / power), counters kept; a power cycle keeps the streak |
| 19 | Fault build: `fault restart`; portal Reboot | Class planned, `crashCount` unchanged |
| 20 | 24 h soak (normal build), Wi-Fi and broker flaps, USB with and without terminal | No `health_watchdog` restart, no half-budget WARN; `watchdog.stackMinFreeBytes` > 1 KB; `logDropped` explained |
| 21 | Simulator holds 25.0 as FLOAT32 and 0x11223344 as UINT32 in each word order, an INT32 -2, a coil, a register 0x0001 read as BOOL; tags configured to match | Every tag publishes the expected value; a wrong address, a stopped simulator or a tag with FC06 as read code gives an invalid tag and a log reason, never 0 and never a bus write |
| 22 | Gateway with Modbus read tags (9600 baud, 2 s timeout): (a) unplug the slave; (b) fault build: `fault hang Modbus01RTU` | (a) tags go invalid (timeouts), no restart; (b) "eModbus worker hung" then restart after about 14.4 s with `health_watchdog (modbus)`. The start-up log line shows the limit |
| 23 | Broker reachable, then blocked for > 5 min (firewall or wrong port at the broker), `mqtt.autoReconnect` true | One "No broker connection for 300 s ... restarting mqtt" every 5 min; reconnects by itself when the broker is back; settings unchanged |
| 24 | Same with `mqtt.autoReconnect` false | No MQTT restart, MQTT stays disconnected until reboot or a Wi-Fi flap |
| 25 | Simulator answering only every other request for one slave (or a noisy line), 10 s scan | That slave's tags stay valid and published with the last value (`ts` = last good reply), no DOWN line; stop it answering entirely: DOWN after 3 failures and tags invalid |
| 26 | Router off at boot, then on after 2 min; once with `wifi.autoReconnect` true, once false | true: retries every `reconnectTimeoutMs`, joins when the router is back, MQTT starts; false: one attempt (plus Arduino's one retry), then "not reconnecting", stays off |
| 27 | Wrong Wi-Fi password | Retries (on), one WARN then at most one per minute, no stuck state |
| 28 | Router with DHCP disabled | true: "no IP" after 30 s, disconnect, retry; false: stays associated ("Acquiring IP..."), gets the IP as soon as DHCP is back |
| 29 | `"ssid": ""` in `system_config.json` | Station off, fault "wifi.ssid empty: Wi-Fi station off, hotspot only", dashboard "Station off", hotspot and portal work |
| 30 | Online, then force a deauth or switch the AP off for 10 s | NETWORK_DOWN once, reconnect (on), NETWORK_UP once, MQTT back; no duplicate events in the log |
| 31 | Fault build, online: (a) `fault drop-event mqtt-connected`, then restart the broker; (b) `fault drop-event network-up`, then switch the AP off for 10 s | "fault: dropped ...", then "... post failed, supervisor polls the link (ISS-040)"; within ~1 s the supervisor logs the new facts and starts (a) publisher and subscriber, (b) mqtt; telemetry resumes, commands work |
| 32 | Command tag (WRITE_ONLY, UINT16) on a slave or simulator: (a) a valid command; (b) `70000`, `"5"`, `5.5`; (c) a retained command (`mosquitto_pub -r`), then reconnect the gateway; (d) gateway offline (AP off), send a command, AP back on; (e) a value the slave refuses (exception 03) | (a) "Write <value> to <tag> confirmed by slave N", register written; (b) one WARN each "rejected: ... for UINT16", nothing written; (c) WARN "ignored: retained (acceptRetained false)" on every reconnect, nothing written (with `acceptRetained: true`: written once per reconnect); (d) not written after reconnect; (e) WARN "Write <value> to <tag> failed: Modbus error 03", the tag's telemetry stays valid |
| 33 | Flash the same firmware to two boards; serial monitor at boot; then `python scripts/hotspot_password.py <MAC from the log>`; join each hotspot; once in safe mode (test 16) | Two different SSIDs `Xpredict_Gateway_XXXX` and passwords `XXXX-XXXX-XXXX`; the script prints the same pair; a Wi-Fi scanner during reset never shows `Xpredict_Gateway` or an open `ESP_xxxxxx`; the boot log's key fingerprint equals the one `pio run` printed; the station still connects; the portal opens at 192.168.4.1; the hotspot also comes up in safe mode |
| 34 | Fault build, configured unit: `fault crash-config on`, then let it reboot; then in the portal re-enter settings and Save; once more with `fault crash-config off` before the save | Crashes 1-2 normal, 3-4 safe mode, from 5 "Running on built-in defaults" on the dashboard (a portal tab left open shows "Reload the page before saving" when the mode changes), hotspot `Xpredict_Gateway_XXXX` reachable, login admin/admin, settings pages show the defaults notice, Save asks first; with the hook still armed: after the save safe mode (crash 4) then defaults again; with `off`: the saved settings load and the unit runs normally; files never formatted (`/api/system` no format fault); the previous file is on flash as `system_config.json.crashed`. Also: `fault hang acquisition` with hourly retries (fault build: 2 min) never reaches defaults |

Report each test with pass/fail, the evidence (log lines, MQTT capture) and the firmware
version from `/api/system`.
