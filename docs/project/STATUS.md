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

1. ISS-029 hardware tests (`hardware-test` checklist tests 11-13; owner's board).
2. ISS-030 empty portal credentials at boot disable authentication (config, web).
3. ISS-034 PsychicHttp receive loops can block the web server (web).
4. ISS-006 task stop/start race (mqtt first, then acquisition, network, system).
5. ISS-005 watchdog, reset reason, boot-loop safe mode (system).
6. ISS-007 / ISS-008 Modbus decoding correctness (modbus).
7. ISS-013 / ISS-012 MQTT command safety (mqtt).

Verified on hardware: ISS-001, ISS-002 (owner, 2026-12-01). Fixed, hardware pending: ISS-029.

Blocked on owner: Q-001 (retained commands) before ISS-013; Q-002 (tag schema) before
FEAT-002 block reads; Q-011 (remote) before any push, PR, CI run or release.

## Open branches (not on `develop` yet)

None. All work branches are merged into local `develop` and kept unpushed for PR history
once Q-011 is answered (otherwise delete them with `git branch -d`). `x-iot-main` is the old
company history: never push it.

## Last session (2026-11-29 … 12-02)

- Set up: Claude Code tooling (skills, `/module`, module agents, scope guard), versioning
  policy, project tracking (STATUS/ISSUES/QUESTIONS/ADRs). Decided: no push until the
  remote is chosen (Q-011); work flow = one `fix/` branch per issue, module agents per step,
  review after each step, docs, local `--no-ff` merge.
- Fixed ISS-001 (fail-safe boot, ADR 0007), ISS-002 (atomic validated saves with `.bak`,
  ADR 0008), ISS-029 (no silent format, portal built into firmware, ADR 0006). Native tests:
  425 passed, 2 skipped (BADC/DCBA, ISS-007); firmware and portal builds reproducible.
- Reviews found and recorded ISS-029 … ISS-037; ISS-003, ISS-017, ISS-019, ISS-030, ISS-033
  partly addressed (see ISSUES.md).
- Owner's test edits (broken `data/tag_config.json`) are in `git stash` `stash@{0}`; drop it
  when no longer needed. PlatformIO rewrites `.vscode/extensions.json` on builds: restore it
  with `git checkout -- .vscode/extensions.json`, never commit it.
- Next: ISS-029 hardware tests 11-13, then `/module config ISS-030`.
