# Status

_Keep this file short: it is loaded into every session. Updated by `/handoff`._

**Version:** v0.1.0 released (tag on `main`); `develop` is the 0.2.0-dev line.
**Phase:** 1, reliability (goal: v1.0.0 after hardware testing, see `docs/VERSIONING.md`).
Phase 0 (pinned dependencies, CI, native tests, removal of core + Nextion modules) is done.

## Next up (in order)

1. Merge the open branches below into `develop`; `/module` needs the tooling on `develop`.
2. ISS-001 safe boot when config is missing or invalid (config, system).
3. ISS-002 atomic config writes (config, web).
4. ISS-006 task stop/start race (mqtt first, then acquisition, network, system).
5. ISS-005 watchdog and reset-reason tracking (system).
6. ISS-007 / ISS-008 Modbus decoding correctness (modbus).
7. ISS-013 / ISS-012 MQTT command safety (mqtt).

Blocked on owner: Q-001 (retained commands) before ISS-013; Q-002 (tag schema) before
FEAT-002 block reads.

## Open branches (not on `develop` yet)

| Branch | Contents | State |
|---|---|---|
| `chore/agent-tooling` | skills, module agents, scope guard | committed locally, not pushed |
| `docs/versioning-policy` | `docs/VERSIONING.md` | committed locally, not pushed |
| `docs/project-tracking` | this file, ISSUES, QUESTIONS, ADRs, CLAUDE.md, `/handoff` | committed locally, not pushed |

## Last session (2026-11-29)

- Reviewed the whole firmware, portal, CI and git setup; findings are ISS-001 … ISS-028.
- Added Claude Code tooling (8 skills, `/module`, 3 agents, scope guard) and verified the
  guard and native tests (11 passed, 2 skipped) locally.
- Committed the versioning policy on its own branch.
- Set up project tracking (this file and its siblings).
- Stopped at: nothing pushed; owner to decide on pushing the three branches and opening PRs.
