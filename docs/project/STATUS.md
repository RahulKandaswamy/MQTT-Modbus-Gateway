# Status

_Keep this file short: it is loaded into every session. Updated by `/handoff`._

**Version:** v0.1.0 released (tag on `main`); `develop` is the 0.2.0-dev line (strict saves
are a breaking API change, so the next release is 0.2.0; see CHANGELOG).
**Phase:** 1, reliability (goal: v1.0.0 after hardware testing, see `docs/VERSIONING.md`).
Phase 0 (pinned dependencies, CI, native tests, removal of core + Nextion modules) is done.

**Local only: no remote decided (Q-011).** Do not push anything (branches or tags). Until a
remote exists there are no PRs and no CI: integrate finished branches into the local
`develop` with `git merge --no-ff <branch>` and run tests and the firmware build locally.

## Next up (in order)

1. Owner hardware tests (`hardware-test` checklist): Modbus 5, 6, 21, 22, 25 (needs a slave or
   simulator); Wi-Fi 26-30 and MQTT 23, 24 (needs the AP and a broker); ISS-005 test 14 for the
   MQTT tasks and 20 (24 h soak); ISS-006 tests 3, 4; ISS-029 11-13; ISS-030; ISS-034;
   `pio test -e esp32-s3-relay-1ch -f test_system_task_target`.
2. ISS-040 lost MQTT/network events (mqtt, network, system): same idea as the Wi-Fi link check.
3. ISS-045 portal listeners and lost edits (web).
4. Q-012 (owner) → ISS-042 crash loop in a recovery step.
5. ISS-003 remaining config validation, ISS-046 leftovers, ISS-041 leftovers.

Blocked on owner: Q-012 before ISS-042; Q-003 (topics, acks) before ISS-009; Q-001 before
ISS-013; Q-002 before ISS-012 / FEAT-002; Q-007 before ISS-017; Q-011 before any push or CI.

Verified on hardware: ISS-001, ISS-002 (owner, 2026-12-01); ISS-005 tests 14-19 for
Acquisition, supervisor, wifi, protocol_dispatcher, and ISS-047 (2026-12-05).
Fixed, hardware pending: ISS-006, 007, 008, 010, 029, 030, 034, 043, 044, 048.

## Open branches (not on `develop` yet)

None. All work branches are merged into local `develop` (ahead of `origin/develop`, not
pushed) and kept for PR history once Q-011 is answered (otherwise `git branch -d` them).
`x-iot-main` is the old company history: never push it.

## Last session (2026-12-02 … 12-11)

- Fixed and merged: ISS-030, 034, 006 (supervisor, ADR 0010/0011), 005 (watchdogs, reset
  record, safe mode, ADR 0012), 047 (restart ROM failure, ADR 0013), 007/008 (Modbus decoder),
  043 (value max age, Modbus liveness, MQTT reconnect, ADR 0014), 010 (per-slave health, ADR
  0015), 048 (hold value on temporary failures, ADR 0016), 044 (Wi-Fi state machine, ADR 0017).
  Each: module agents per step, a review, fixes, docs. 1156 native tests pass; both firmware
  envs build (`esp32-s3-relay-1ch`, `-faultinject` for watchdog tests).
- Owner decisions: auto-reconnect off = no reconnect (MQTT and Wi-Fi), but an associated
  station without IP waits for DHCP; MQTT restarts with unchanged settings after 5 min without
  broker (auto-reconnect on only); bad Modbus replies and NaN mark tags invalid.
- `docs/architecture/event-handling.md` explains the event path in six stages (before/now).
- The owner's board runs the normal firmware from `develop` (as of 12-05); its
  `tag_config.json` is the broken test file (0 tags). `stash@{0}` holds that test edit; drop it
  when no longer needed. PlatformIO rewrites `.vscode/extensions.json`: restore with
  `git checkout -- .vscode/extensions.json`, never commit it.
