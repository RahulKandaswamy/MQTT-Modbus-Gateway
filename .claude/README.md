# Claude Code tooling for this repository

Project skills, agents and guards used when working on the gateway with Claude Code.
Everything here is versioned with the code.

## Layout

| Path | What |
|---|---|
| `modules.json` | Which files belong to which firmware module, their test filters and extra skills. Source of truth for scoping. |
| `skills/firmware-conventions` | Coding rules: lifecycle, task stop/start, callbacks, validation, logging |
| `skills/native-testing` | Host unit tests with `pio test -e native`, making modules testable |
| `skills/modbus-reference` | Function codes, frames, word orders, eModbus behaviour |
| `skills/mqtt-contract` | MQTT topics/payloads and what counts as a breaking change |
| `skills/config-schema-change` | Checklist for config/tag schema changes |
| `skills/portal-change` | Portal build and REST API sync |
| `skills/release` | Release/rc/hotfix procedure (policy: `docs/VERSIONING.md`) |
| `skills/hardware-test` | Flashing, test bench, reliability checklist |
| `skills/module` | `/module <name> "<task>"`: runs scoped module work end to end |
| `agents/module-dev.md` | Works inside one module, adds tests, runs them |
| `agents/test-runner.md` | Read-only: runs tests/builds and reports (cheap model) |
| `agents/module-reviewer.md` | Read-only: reviews a module's diff |
| `settings.json` | Scope-guard hook; agent worktrees branch from local HEAD |

## How module scoping works

1. `module-dev` writes the module name to `.claude/active-module` (git-ignored).
2. The `PreToolUse` hook (`scripts/scope_guard.mjs`) blocks Edit/Write outside that module's
   paths and `shared.paths`. Without the marker file nothing is blocked.
3. Before reporting, `node scripts/check_scope.mjs <module>` checks the whole diff
   (it also catches edits made through the shell, which the hook cannot see).

Useful commands:

```bash
node scripts/check_scope.mjs --list      # modules and test filters
node scripts/check_scope.mjs --verify    # every src/ and include/ file has exactly one owner
node scripts/check_scope.mjs mqtt        # is this branch's diff inside the mqtt module?
```

When adding a source file, make sure a module's `paths` covers it (run `--verify`).

## Usage

```
/module mqtt "make mqtt_stop wait for the task to exit"
/module modbus,config "reject tags whose quantity does not match dataType" --worktree
```

Or ask in plain words ("fix the FLOAT32 word order in the modbus module and test it").
