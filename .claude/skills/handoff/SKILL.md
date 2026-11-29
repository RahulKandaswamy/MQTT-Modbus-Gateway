---
name: handoff
description: End-of-session handoff for this gateway project - updates docs/project/STATUS.md (where things stand, next steps, open branches, last-session note), records new issues, open questions and decisions, and checks nothing is left unsaved, so the next session or agent can resume from the repo alone. Use when the user says /handoff, wraps up, ends or switches the session, or asks to save the project state.
---

# /handoff - save project state for the next session

The next session starts with only `CLAUDE.md` (which loads `docs/project/STATUS.md`) and the
repo. Anything not written down here is lost. Keep it factual and short.

## 1. Collect

```bash
git status --short
git branch --show-current
git branch -vv                          # local branches, ahead/behind, upstream
git log --oneline -10 develop
git log --oneline develop..HEAD         # work on this branch not yet on develop
git worktree list
```

Also review this conversation: what was done, decided, found, asked, and left unfinished.
Check for linked agent sessions/worktrees still holding work.

## 2. Update the state files

Edit them on the branch that will merge first (usually the current work branch). If the
working tree belongs to another task, say so and ask where to put the update.

**`docs/project/STATUS.md`** (stays under ~60 lines; it is loaded every session)
- Version / phase line: change only if it changed.
- "Next up": reorder or replace so item 1 is truly the next action. Reference IDs
  (`ISS-`, `FEAT-`, `Q-`), not prose descriptions of them.
- "Open branches": every local branch not merged into `develop`, with contents and state
  (uncommitted / committed / pushed / PR open / merged). Remove merged ones.
- "Last session (YYYY-MM-DD)": replace the previous note (git history keeps old ones).
  3-6 bullets: done, verified how, stopped at, what the owner must do next.

**`docs/project/ISSUES.md`**
- New bugs found → new `ISS-nnn` (next free number), with module, severity, problem,
  location, "Done when".
- Work started → `in progress (<branch>)`; fixed → `fixed (<branch or PR>)`.
- Never renumber or reuse IDs.

**`docs/project/QUESTIONS.md`**
- New owner decisions needed → `Q-nnn` with options, recommendation, what it blocks.
- Answered → write the answer, then move it: design decision → new ADR; work → issue.

**`docs/decisions/`**
- Each decision made this session → new ADR from `0000-template.md`, next number, and a
  row in `docs/decisions/README.md`. Do not edit accepted ADRs; supersede them.

**`CHANGELOG.md`** (once it exists): behaviour changes not yet listed under
`## [Unreleased]`.

Do not record what git already shows (diffs, commit lists) or what is only relevant to
this conversation.

## 3. Check nothing is lost

- Uncommitted changes: list them for the user. Do not commit or push unless the user says
  so; offer to.
- Branches with commits not pushed: list them.
- `.claude/active-module` must not exist (`rm` it if a module agent left it behind).
- Personal assistant memory: only update it for the owner's working preferences; project
  facts belong in the files above.

## 4. Report

One short message: what was updated (files and IDs), what is uncommitted or unpushed, and
the first item of "Next up".
