# Status

_Keep this file short: it is loaded into every session. Updated by `/handoff`._

**Version:** v0.1.0 released (tag on `main`); `develop` is the 0.2.0-dev line.
**Phase:** 1, reliability (goal: v1.0.0 after hardware testing, see `docs/VERSIONING.md`).
Phase 0 (pinned dependencies, CI, native tests, removal of core + Nextion modules) is done.

**Local only: no remote decided (Q-011).** Do not push anything (branches or tags). Until a
remote exists there are no PRs and no CI: integrate finished branches into the local
`develop` with `git merge --no-ff <branch>` and run tests and the firmware build locally.

## Next up (in order)

1. ISS-002 atomic config writes (config, web).
2. ISS-029 corrupt LittleFS reformat loses the portal page (config, web).
3. ISS-030 empty portal credentials disable authentication (config, web).
4. ISS-006 task stop/start race (mqtt first, then acquisition, network, system).
5. ISS-005 watchdog and reset-reason tracking (system).
6. ISS-007 / ISS-008 Modbus decoding correctness (modbus).
7. ISS-013 / ISS-012 MQTT command safety (mqtt).

Waiting for hardware: ISS-001 is fixed and host-tested but not yet run on a board
(`hardware-test` checklist test 2; needs the owner's board and OK to flash).

Blocked on owner: Q-001 (retained commands) before ISS-013; Q-002 (tag schema) before
FEAT-002 block reads; Q-011 (remote) before any push, PR, CI run or release.

## Open branches (not on `develop` yet)

None. `chore/agent-tooling`, `docs/versioning-policy` and `docs/project-tracking` were
merged into local `develop` on 2026-11-29 and kept, unpushed, so they can still be pushed
for PR history once Q-011 is answered (otherwise delete them with `git branch -d`).

## Last session (2026-11-29)

- Set up tooling, versioning policy and project tracking; owner decided nothing is pushed
  until the remote is chosen (Q-011), so branches are merged into local `develop`.
- Fixed ISS-001 on `fix/iss-001-safe-boot` in three module steps (config, system, web),
  each verified with host tests, firmware build, scope check and review; merged locally.
  Native tests: 152 passed, 2 skipped (BADC/DCBA, ISS-007).
- Reviews found ISS-029 … ISS-033 (recorded); a review also caught a boot-order race that
  would have left MQTT down for a session (fixed before merge).
- First `CHANGELOG.md` entries under Unreleased; README documents tag rules, the recovery
  login and the new `/api/system` fault objects.
- Next: ISS-002 with `/module config ISS-002`, or the ISS-001 hardware test.
