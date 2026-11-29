# Status

_Keep this file short: it is loaded into every session. Updated by `/handoff`._

**Version:** v0.1.0 released (tag on `main`); `develop` is the 0.2.0-dev line.
**Phase:** 1, reliability (goal: v1.0.0 after hardware testing, see `docs/VERSIONING.md`).
Phase 0 (pinned dependencies, CI, native tests, removal of core + Nextion modules) is done.

**Local only: no remote decided (Q-011).** Do not push anything (branches or tags). Until a
remote exists there are no PRs and no CI: integrate finished branches into the local
`develop` with `git merge --no-ff <branch>` and run tests and the firmware build locally.

## Next up (in order)

1. ISS-001 safe boot when config is missing or invalid (config, system).
2. ISS-002 atomic config writes (config, web).
3. ISS-006 task stop/start race (mqtt first, then acquisition, network, system).
4. ISS-005 watchdog and reset-reason tracking (system).
5. ISS-007 / ISS-008 Modbus decoding correctness (modbus).
6. ISS-013 / ISS-012 MQTT command safety (mqtt).

Blocked on owner: Q-001 (retained commands) before ISS-013; Q-002 (tag schema) before
FEAT-002 block reads; Q-011 (remote) before any push, PR, CI run or release.

## Open branches (not on `develop` yet)

None. `chore/agent-tooling`, `docs/versioning-policy` and `docs/project-tracking` were
merged into local `develop` on 2026-11-29 and kept, unpushed, so they can still be pushed
for PR history once Q-011 is answered (otherwise delete them with `git branch -d`).

## Last session (2026-11-29)

- Reviewed the whole firmware, portal, CI and git setup; findings are ISS-001 … ISS-028.
- Added Claude Code tooling (8 skills, `/module`, 3 agents, scope guard) and verified the
  guard and native tests (11 passed, 2 skipped) locally.
- Added the versioning policy and project tracking (this file, ISSUES, QUESTIONS, ADRs).
- Owner decided: nothing is pushed until the remote is chosen (Q-011); all three branches
  merged into local `develop` instead of PRs.
- Next: start ISS-001 with `/module config ISS-001`.
