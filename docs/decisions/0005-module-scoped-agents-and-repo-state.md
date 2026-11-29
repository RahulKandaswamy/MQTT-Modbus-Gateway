# 0005. Module-scoped agents, project state in the repo

- **Status:** Accepted
- **Date:** 2026-11-29
- **Related:** `.claude/README.md`, `CLAUDE.md`, Q-010

## Context

Development is done with Claude Code sessions and sub-agents. Sessions end, agents start
without context, and parallel agents work in separate git worktrees. Without shared state,
each one re-discovers the same facts, and parallel edits collide.

## Decision

- Work on firmware is split into modules defined in `.claude/modules.json`. A `module-dev`
  agent works inside one module; a hook and `scripts/check_scope.mjs` enforce the scope.
  `test-runner` and `module-reviewer` are read-only.
- Project state lives in the repository: `docs/project/STATUS.md` (loaded into every session
  through `CLAUDE.md`), `ISSUES.md`, `QUESTIONS.md`, and ADRs in `docs/decisions/`.
- Only the main session writes state files; agents report back. Each session ends with
  `/handoff`.
- Personal assistant memory holds only the owner's working preferences, not project facts.

## Consequences

- State is reviewed in PRs and travels with branches; any session or worktree can resume
  from the repo alone.
- `STATUS.md` must stay short because it is loaded every time.
- Issue status changes ride along with the fix PRs; no separate tracking commits.
- Revisit the issue file when a second developer joins (Q-010).
