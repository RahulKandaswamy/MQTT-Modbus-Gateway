# Status

_Keep this file short: it is loaded into every session. Updated by `/handoff`._

**Version:** v0.1.0 released (tag on `main`); `develop` is the 0.2.0-dev line (strict saves
are a breaking API change, so the next release is 0.2.0; see CHANGELOG).
**Phase:** 1, reliability (goal: v1.0.0 after hardware testing, see `docs/VERSIONING.md`).
Phase 0 (pinned dependencies, CI, native tests, removal of core + Nextion modules) is done.

**Local only: no remote decided (Q-011).** Do not push anything (branches or tags). Until a
remote exists there are no PRs and no CI: integrate finished branches into the local
`develop` with `git merge --no-ff <branch>` and run tests and the firmware build locally.

**Deadline (owner, 2026-12-12): deliver in 2 weeks, at most 3 (by 2027-01-02).** Only fix
what can give wrong data, unsafe writes, or a unit that needs USB in the field; everything
else waits. Deployment: one gateway per customer site, own broker each; write commands over
MQTT are used in production; updates by USB only (no OTA); TLS later.

## Next up (in order): must-fix for the delivery

1. Owner hardware tests this week (`hardware-test` checklist): Modbus 5, 6, 21, 22, 25; Wi-Fi
   26-30; MQTT 23, 24; 3, 4, 14 (MQTT tasks), 20 (24 h soak); ISS-029 11-13; ISS-030; ISS-034;
   31 (ISS-040, fault build); `pio test -e esp32-s3-relay-1ch -f test_system_task_target`.
   Any failure goes first.
2. ISS-014 + ISS-013 command safety (mqtt, config): ADR 0019, value range checks; plus the
   ISS-009 part where a write refused by the slave marks the tag invalid.
3. ISS-020 per-unit hotspot credentials (network): ADR 0020.
4. ISS-017 minimal (web, config): passwords not returned by `GET /api/config`, "absent = keep"
   on save (not blocked: only the login part waits for Q-007, and ADR 0020's derivation could
   serve Q-007 option b).
5. Q-012 (owner) → ISS-042 crash loop in a recovery step.
6. Small: ISS-045 portal listeners, ISS-016 status topic after a stop, ISS-018 hide the portal
   firmware upload, ISS-026 one version number.
7. Week 3: buffer, final 24 h soak, release candidate.

Can wait (after the delivery): ISS-003 leftovers, 009 acks (Q-003), 011, 012 (Q-002), 015
TLS, 021, 023/035 and FEAT-008 OTA, 027 CI (Q-011), all `low` issues, all FEAT items.

Blocked on owner: Q-012 before ISS-042; Q-007 before the ISS-017 login part; Q-003 before
ISS-009 acks; Q-002 before ISS-012 / FEAT-002; Q-011 before any push or CI.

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
