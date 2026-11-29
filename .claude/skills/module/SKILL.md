---
name: module
description: Starts scoped work on one or more gateway firmware modules - spawns the module-dev agent limited to that module (optionally in its own git worktree), then verifies scope and tests with test-runner and reviews with module-reviewer. Use when the user says /module, or asks to work on, fix, or test a specific module (modbus, mqtt, network, config, acquisition, web, system).
argument-hint: <module>[,<module>...] "<task>" [--worktree] [--commit]
---

# /module - scoped module work

Arguments: `$ARGUMENTS`

Format: `<module>[,<module>...] "<task>" [--worktree] [--commit]`.
Examples: `/module mqtt "make mqtt_stop wait for the task to exit"`,
`/module modbus,config "reject tags whose quantity does not match dataType" --worktree`.

## Steps

1. **Parse.** Module names must be keys of `modules` in `.claude/modules.json`
   (`node scripts/check_scope.mjs --list`). Unknown name or no task → ask the user once.
   If the task clearly spans modules that depend on each other (e.g. a new config field and
   the module that uses it), say so and propose running them one after another, the
   provider (config, system headers) first.

2. **Choose where it runs.**
   - One module, small task, clean working tree: run here (no worktree).
   - Several modules in parallel, or `--worktree`, or the working tree has uncommitted
     changes: one worktree per module (Agent tool `isolation: "worktree"`). Worktrees
     branch from the current local HEAD (`worktree.baseRef: "head"` in
     `.claude/settings.json`), so be on `develop` (or the intended base) first; uncommitted
     changes are not carried over. Branch name: `fix/<module>-<slug>` or
     `feature/<module>-<slug>`.
   - Never run two module-dev agents in the same working copy at the same time
     (they would share `.claude/active-module`).

3. **Spawn module-dev** (subagent_type `module-dev`), one per module, in parallel when
   using worktrees. The prompt contains: module name, the task in full, the branch/worktree,
   whether to commit (`--commit`), and anything from this conversation the agent needs
   (bug details, file:line references). Agents start cold: be specific.

4. **Verify each result yourself; the agent's report is not proof.**
   - `node scripts/check_scope.mjs <module>` in that working copy.
   - Spawn `test-runner` with scope `<module>` plus `firmware` (cheap model, read-only).
   - For non-trivial changes spawn `module-reviewer` for the module.
   - Make sure `.claude/active-module` was removed.

5. **Report to the user** per module: what changed, test results (as run by test-runner),
   review findings, scope result, and the "Needs outside this module" list. Offer the next
   step (fix review findings, run the outside changes as their own /module task, commit/PR).
   Do not push or open PRs unless the user asks.
