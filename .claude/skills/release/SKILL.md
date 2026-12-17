---
name: release
description: Cut a release, release candidate or hotfix of this gateway following docs/VERSIONING.md - choosing the version number, setting it in the code, CHANGELOG, annotated tags, pushing safely, and the GitHub Release. Use when asked to release, tag, bump the version, or prepare a hotfix.
---

# Releasing

`docs/VERSIONING.md` is the policy. This skill is the operating procedure; when the two
disagree, the policy wins and this file should be fixed.

## Safety rules (never break these)

- **Never `git push --tags`.** This clone holds old tags from the company repository
  (`v2.0.0-beta` … `v3.4.2-dev`) that point at history with old credentials. Push one tag
  at a time: `git push origin vX.Y.Z`.
- Never push `x-iot-main` or anything based on `upstream/*` to `origin`.
- Never move or delete a pushed tag; ship a new PATCH instead.
- Tagging, pushing and publishing a GitHub Release are outward-facing: show the user the
  exact version, tag, commit and changelog entry and get an explicit yes before each push.
- Final tags only on `main`; `-rc.N` tags only on `release/X.Y`.

## 1. Pick the version

1. Find the last release: `git describe --tags --abbrev=0 origin/main` and
   `git ls-remote --tags origin` (only these tags are real releases).
2. Read the commits since it: `git log --oneline <lastTag>..develop`.
3. Apply the rules (`feat` / `fix` / breaking, and the pre-1.0 rule: while on 0.x a breaking
   change bumps MINOR, anything else bumps PATCH). If in doubt, the higher level.

## 2. Set the version everywhere

Until build-time injection from `git describe` exists, set it by hand in the release commit:

| File | What |
|---|---|
| `include/system_service.h` | `#define GATEWAY_VERSION "X.Y.Z"` (or `X.Y.Z-rc.N`) |
| `portal/src/components/sidebar.js` | displayed version (until it reads `/api/system`) |
| `portal/package.json` | `"version"` (optional, keep in step) |
| `docs/VERSIONING.md` §9 | version history row |

Then `grep -rn "<old version>" include portal/src` to catch leftovers, and rebuild the
portal if it changed (`portal-change` skill).

## 3. CHANGELOG.md

Keep a Changelog format. Move entries from `## [Unreleased]` into
`## [X.Y.Z] - YYYY-MM-DD` grouped as Added / Changed / Fixed / Removed / Security; breaking
changes first, marked **BREAKING**. Create the file on the first release if it does not
exist. Write entries for users of the gateway (what changed on the device), not a commit dump.

## 4. Branch, tag, push (regular release)

Follow `docs/VERSIONING.md` §3 (release branch → rc tags → hardware test → PR to `main` →
tag on `main` → GitHub Release → back-merge to `develop` and set `X.(Y+1).0-dev`).
Hotfixes: §4. Commit message: `chore(release): X.Y.Z`.

Before tagging, confirm:
- CI green on the commit being tagged.
- `GATEWAY_VERSION` in that commit equals the tag without the `v`.
- The commit is on `main` (final) or `release/X.Y` (rc): `git branch -r --contains <sha>`.

Tag: `git tag -a vX.Y.Z -m "vX.Y.Z: <one-line summary>"`.

## 5. GitHub Release

Never attach `firmware.bin`: it contains the hotspot key and the repo is public (ADR 0020). The
CI binaries use a throwaway key and are not for units. Build the tagged commit locally with the
real key and give the owner these files to keep privately, renamed with the version
(`mqtt-modbus-gateway-vX.Y.Z-firmware.bin`, `-bootloader.bin`, `-partitions.bin`,
`-littlefs.bin`), plus SHA-256 sums. GitHub Release body = the changelog section, plus a warning that
`littlefs.bin` overwrites device configuration. Mark `-rc.N` releases as pre-release.
`gh` is not installed on this machine; if it is still missing, give the user the steps for
the GitHub web UI.
