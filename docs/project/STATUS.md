# Status

_Keep this file short: it is loaded into every session. Updated by `/handoff`._

**Version:** v0.1.0 released (tag on `main`); `develop` is the 0.2.0-dev line.
**Phase:** 1, reliability (goal: v1.0.0 after hardware testing, see `docs/VERSIONING.md`).
Phase 0 (pinned dependencies, CI, native tests, removal of core + Nextion modules) is done.

**Local only: no remote decided (Q-011).** Do not push anything (branches or tags). Until a
remote exists there are no PRs and no CI: integrate finished branches into the local
`develop` with `git merge --no-ff <branch>` and run tests and the firmware build locally.

## Next up (in order)

1. ISS-030 empty portal credentials at boot disable authentication (config, web).
2. ISS-034 PsychicHttp receive loops can block the web server (web).
3. ISS-006 task stop/start race (mqtt first, then acquisition, network, system).
4. ISS-005 watchdog and reset-reason tracking (system).
5. ISS-007 / ISS-008 Modbus decoding correctness (modbus).
6. ISS-013 / ISS-012 MQTT command safety (mqtt).

ISS-001 and ISS-002 are verified on hardware (owner, 2026-12-01). ISS-029 is fixed and
host-tested, waiting for hardware (`hardware-test` checklist tests 11-13).

Blocked on owner: Q-001 (retained commands) before ISS-013; Q-002 (tag schema) before
FEAT-002 block reads; Q-011 (remote) before any push, PR, CI run or release.

## Open branches (not on `develop` yet)

None. `chore/agent-tooling`, `docs/versioning-policy` and `docs/project-tracking` were
merged into local `develop` on 2026-11-29 and kept, unpushed, so they can still be pushed
for PR history once Q-011 is answered (otherwise delete them with `git branch -d`).

## Last session (2026-12-02)

- ISS-001/ISS-002 verified on hardware by the owner (all tests pass).
- Fixed ISS-029 on `fix/iss-029-fs-format-embedded-portal`, merged locally: LittleFS is
  probed instead of `begin(true)`, formatted only when unreadable or blank, reported via
  `config.fsFormatted`; the portal is built into the firmware (ADR 0006, `portal/build/`,
  `portal/embed_portal.py`); `GET /api/config` returns the running config; `npm run dev`
  proxies to a device (`GATEWAY_URL`). Native tests: 425 passed, 2 skipped (ISS-007).
- CI portal check now covers `portal/build/index.html`; recorded ISS-037 (portal forms skip
  valid 0 values).
- Owner's test edits (broken `data/tag_config.json`, `.vscode/extensions.json`) are in
  `git stash` (`stash@{0}`); PlatformIO rewrites `.vscode/extensions.json` on builds.
- Next: ISS-029 hardware tests 11-13, then ISS-030.
