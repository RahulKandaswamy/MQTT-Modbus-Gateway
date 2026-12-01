# MQTT-Modbus IoT Gateway

Industrial ESP32-S3 gateway firmware: polls Modbus RTU slaves over RS485, publishes tag
values to MQTT, accepts write commands over MQTT, configured through a built-in web portal.
Goal: Teltonika-grade reliability (runs unattended for months, recovers from every fault
without a USB cable).

Stack: PlatformIO + Arduino (ESP32-S3, 16 MB flash, 8 MB OPI PSRAM), FreeRTOS, eModbus,
PsychicMqttClient, PsychicHttp, ArduinoJson 7. Portal: Vite vanilla-JS in `portal/`,
built into `portal/build/index.html` and embedded in the firmware (ADR 0006); LittleFS holds
configuration only. See `README.md` for hardware and layout.

## Project state: read before starting work

@docs/project/STATUS.md

- Known bugs and planned work: `docs/project/ISSUES.md` (IDs `ISS-nnn`, `FEAT-nnn`)
- Questions waiting for the owner: `docs/project/QUESTIONS.md` (`Q-nnn`)
- Decisions and why: `docs/decisions/` (ADRs, `NNNN-title.md`)
- Versioning, branching, releases: `docs/VERSIONING.md`

Project facts belong in these files, not in personal memory, so every session, worktree
and agent sees the same state. Update them as described in "Keeping state" below.

## Commands

```bash
pio test -e native                    # host unit tests (CI runs the same)
pio test -e native -f "test_modbus*"  # one module's tests
pio run -e esp32-s3-relay-1ch         # firmware build
cd portal && npm run build            # rebuild portal/build/index.html (commit it)
```

On this Windows machine `pio` may not be on PATH: use `~/.platformio/penv/Scripts/pio.exe`.
Flashing (`-t upload`, `-t uploadfs`) needs the owner's explicit yes; `uploadfs` overwrites
the device configuration.

## Rules

- Branches and commits follow `docs/VERSIONING.md`: `feature/ fix/ chore/ docs/` off
  `develop`, PRs only, Conventional Commits (`fix(mqtt): ...`).
- Never `git push --tags` (old company tags are in this clone). Never push `x-iot-main` or
  anything based on `upstream/*`. Never commit real credentials.
- Firmware code follows the `firmware-conventions` skill; tests follow `native-testing`.
- Module work goes through `/module` (scoped `module-dev` agents, `.claude/modules.json`).

## Keeping state

| File | Who updates it | When |
|---|---|---|
| `STATUS.md` | main session, via `/handoff` | end of every session |
| `ISSUES.md` | main session | new finding → add; fix → mark `fixed` in the same PR as the fix |
| `QUESTIONS.md` | main session | new open question → add; answered → move to an ADR or issue |
| `docs/decisions/` | main session | a decision is made → new ADR file (never edit an accepted ADR; supersede it) |
| `CHANGELOG.md` | the PR that changes behaviour | `## [Unreleased]` entry |

`module-dev` agents never edit these files; they report findings and the main session
records them. Do not record what git or the code already shows (diffs, who changed what).
