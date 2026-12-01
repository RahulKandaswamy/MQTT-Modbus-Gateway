# Status

_Keep this file short: it is loaded into every session. Updated by `/handoff`._

**Version:** v0.1.0 released (tag on `main`); `develop` is the 0.2.0-dev line.
**Phase:** 1, reliability (goal: v1.0.0 after hardware testing, see `docs/VERSIONING.md`).
Phase 0 (pinned dependencies, CI, native tests, removal of core + Nextion modules) is done.

**Local only: no remote decided (Q-011).** Do not push anything (branches or tags). Until a
remote exists there are no PRs and no CI: integrate finished branches into the local
`develop` with `git merge --no-ff <branch>` and run tests and the firmware build locally.

## Next up (in order)

1. ISS-029 corrupt LittleFS reformat loses the portal page and backups (config, web).
2. ISS-030 empty portal credentials at boot disable authentication (config, web).
3. ISS-034 PsychicHttp receive loops can block the web server (web).
4. ISS-006 task stop/start race (mqtt first, then acquisition, network, system).
5. ISS-005 watchdog and reset-reason tracking (system).
6. ISS-007 / ISS-008 Modbus decoding correctness (modbus).
7. ISS-013 / ISS-012 MQTT command safety (mqtt).

Waiting for hardware: ISS-001 and ISS-002 are fixed and host-tested but not yet run on a
board (`hardware-test` checklist tests 2, 7 and 8; needs the owner's board and OK to flash).

Blocked on owner: Q-001 (retained commands) before ISS-013; Q-002 (tag schema) before
FEAT-002 block reads; Q-011 (remote) before any push, PR, CI run or release.

## Open branches (not on `develop` yet)

None. `chore/agent-tooling`, `docs/versioning-policy` and `docs/project-tracking` were
merged into local `develop` on 2026-11-29 and kept, unpushed, so they can still be pushed
for PR history once Q-011 is answered (otherwise delete them with `git branch -d`).

## Last session (2026-12-01)

- Fixed ISS-002 on `fix/iss-002-atomic-config-writes` (config: atomic store with `.tmp`,
  strict save validation, `.bak` and boot fallback, upload lock with stale reclaim; web: save
  and upload routes, JSON replies, reboot timer, portal shows rejections), merged locally.
  Native tests: 351 passed, 2 skipped (BADC/DCBA, ISS-007).
- Reviews caught: a good config deleted on low memory during a save, ArduinoJson's
  "too large" limit reported as low memory (would block saves forever), an abandoned upload
  holding the lock, `SERIAL_8N2` rejected by the strict save; all fixed before merge.
- Recorded ISS-034 (PsychicHttp receive loops), ISS-035 (http_client tag download),
  ISS-036 (web edge cases); ISS-019, ISS-030, ISS-033 partly fixed.
- Pre-1.0 versioning: strict saves are a breaking API change, so the next release from
  `develop` is 0.2.0 (see CHANGELOG).
- Next: ISS-029 with `/module config ISS-029`, or the ISS-001/ISS-002 hardware tests.
