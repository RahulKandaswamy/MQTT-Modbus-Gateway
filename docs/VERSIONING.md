# Versioning and Release Policy

This document defines how the MQTT-Modbus IoT Gateway is versioned, branched and released.
It applies to the firmware, the web portal and the LittleFS image, which are always released
together under one version number.

**Summary**

- Versions follow **Semantic Versioning 2.0.0**: `MAJOR.MINOR.PATCH`, e.g. `1.4.2`.
- Every release is an annotated git tag `vMAJOR.MINOR.PATCH` on `main`.
- Branching follows a simplified **Git Flow**: `main` (released code only), `develop`
  (integration), plus short-lived `feature/`, `fix/`, `release/` and `hotfix/` branches.
- Current release: **v0.1.0**. The project stays on `0.x` until the reliability work is done
  and tested on hardware, then releases **v1.0.0**.

---

## 1. Version format

```
MAJOR.MINOR.PATCH[-PRERELEASE]
  1  .  4  .  2
  1  .  5  .  0  -rc.1
```

| Part | Increase when | Reset |
|---|---|---|
| **MAJOR** | A change breaks compatibility with devices, configs or integrations already in use | MINOR and PATCH to 0 |
| **MINOR** | New functionality is added in a backward-compatible way | PATCH to 0 |
| **PATCH** | Only bug fixes or internal improvements, no new behaviour | nothing |

### What counts as a public interface

A change is **breaking (MAJOR)** if it changes any of these in a way that existing users must
react to:

| Interface | Breaking example |
|---|---|
| `system_config.json` schema | Renaming or removing a field, changing a field's meaning or unit |
| `tag_config.json` schema | Restructuring tags into devices/request blocks, renaming enum values |
| MQTT topics and payloads | Changing the JSON payload fields (`id`, `ts`, `value`, `type`), status/LWT topic, command format |
| Web portal REST API (`/api/...`) | Removing or renaming an endpoint or response field |
| Flash layout | Changing the partition table or LittleFS layout (needs a USB re-flash) |
| Hardware defaults | Changing default pins or serial settings that deployed boards rely on |

**MINOR** examples: Modbus TCP support, live tag values in the portal, a new optional config
field with a safe default, a new API endpoint, a new tag data type.

**PATCH** examples: fixing FLOAT32 word order, fixing a memory leak, better log messages,
performance improvements, documentation.

If in doubt between two levels, pick the higher one.

### Pre-1.0 rule (`0.x.y`)

While the major version is 0 the interfaces are still settling:

- **Breaking change** → bump **MINOR** (`0.1.0` → `0.2.0`)
- **New feature or fix** → bump **PATCH** (`0.2.0` → `0.2.1`)

**v1.0.0** is released when the Phase 1 reliability work (safe config handling, task
lifecycle, watchdog, Modbus/MQTT robustness) is complete and has passed testing on real
hardware. From then on, the full rules above apply.

### Pre-release identifiers

| Suffix | Meaning | Where it appears |
|---|---|---|
| `-dev` | Development build, not for deployment | Version string on `develop`, e.g. `1.5.0-dev` |
| `-rc.N` | Release candidate N, for hardware testing | Tags on a `release/x.y` branch, e.g. `v1.5.0-rc.1` |
| *(none)* | Final release | Tags on `main` only |

Ordering: `1.5.0-dev` < `1.5.0-rc.1` < `1.5.0-rc.2` < `1.5.0`.

---

## 2. Branching model

```
main      ──●──────────────────────●────────●──────────  released code only, every merge is tagged
           v1.0.0                 v1.1.0   v1.1.1
             \                    /  \      /
release/1.1   \           ●──●──●     \    /             stabilisation: fixes, version bump, changelog
               \         /             \  /
hotfix/1.1.1    \       /               ●                urgent fix for released firmware
                 \     /                 \
develop     ──────●───●───●──────●────────●────────────  integration, always builds and passes CI
                   \ /     \    /
feature/...         ●       ●──●                         one branch per change
```

| Branch | Created from | Merged into | Purpose |
|---|---|---|---|
| `main` | n/a | n/a | Production. Only release and hotfix merges; every merge commit is tagged. |
| `develop` | `main` | n/a | Day-to-day integration of finished work for the next release. |
| `feature/<name>` | `develop` | `develop` | New functionality, e.g. `feature/modbus-tcp` |
| `fix/<name>` | `develop` | `develop` | Bug fix for the next regular release, e.g. `fix/float-word-order` |
| `chore/<name>`, `docs/<name>`, `refactor/<name>` | `develop` | `develop` | Tooling, documentation, restructuring |
| `release/<major>.<minor>` | `develop` | `main` and `develop` | Freeze for testing a release. No new features. |
| `hotfix/<major>.<minor>.<patch>` | the release tag on `main` | `main` and `develop` | Urgent fix for firmware already deployed |

Rules:

1. Never commit directly to `main` or `develop`; use pull requests (enforced by branch
   protection on GitHub).
2. Pull requests merge only when CI is green.
3. Delete `feature/`, `fix/`, `release/` and `hotfix/` branches after merging.

---

## 3. Release process (regular release)

Example: releasing **1.1.0** from `develop`.

1. **Create the release branch**
   ```bash
   git checkout develop
   git pull
   git checkout -b release/1.1
   ```
2. **Set the version** to `1.1.0-rc.1` (see section 6) and update `CHANGELOG.md`. Commit:
   ```bash
   git commit -am "chore(release): 1.1.0-rc.1"
   git tag -a v1.1.0-rc.1 -m "Release candidate 1.1.0-rc.1"
   git push -u origin release/1.1
   git push origin v1.1.0-rc.1
   ```
3. **Test on hardware.** Flash test units with a local build of the tag (real hotspot key,
   section 7), not the CI binaries. Fix problems directly on
   `release/1.1` and tag `rc.2`, `rc.3`, … as needed.
4. **Finalise.** Set the version to `1.1.0`, finish the changelog, commit, then open a pull
   request `release/1.1` → `main` and merge it once CI is green.
5. **Tag the release on `main`**
   ```bash
   git checkout main
   git pull
   git tag -a v1.1.0 -m "v1.1.0: <one-line summary>"
   git push origin v1.1.0
   ```
6. **Publish a GitHub Release** for `v1.1.0` with the changelog entry and the binaries
   (section 7).
7. **Back-merge** `release/1.1` into `develop` through a pull request, set `develop`'s version
   to `1.2.0-dev`, and delete `release/1.1`.

## 4. Hotfix process

Example: devices running **1.1.0** crash on MQTT reconnect.

```bash
git checkout -b hotfix/1.1.1 v1.1.0
# fix the bug, set version to 1.1.1, update CHANGELOG.md, commit
git push -u origin hotfix/1.1.1
```

1. Pull request `hotfix/1.1.1` → `main`, merge when green.
2. Tag `v1.1.1` on `main` and publish the GitHub Release.
3. Pull request `hotfix/1.1.1` → `develop` so the fix is not lost, then delete the branch.

---

## 5. Tags

- Release tags are **annotated** and prefixed with `v`: `git tag -a v1.1.0 -m "..."`.
- Final release tags exist **only on `main`**. Release-candidate tags live on `release/` branches.
- A pushed tag is **never moved or deleted**. If a release is wrong, release a new PATCH version.
- Push tags **one at a time** (`git push origin <tag>`). **Never use `git push --tags`**: this
  local repository also holds old tags fetched from the upstream company repository
  (`v2.0.0-beta` … `v3.4.2-dev`). They belong to a different history, are not part of this
  versioning scheme, and must not be published.

## 6. Where the version is defined

| Location | Current value | Purpose |
|---|---|---|
| `include/system_service.h` → `GATEWAY_VERSION` | `3.4.2-dev` (outdated) | Reported by `/api/system` as `fwVersion` |
| `portal/src/components/sidebar.js` | `Firmware v2.1.0` (hardcoded, outdated) | Shown in the portal sidebar |

**Target (to implement):** the git tag is the single source of truth.

- CI and local builds inject the version at build time, e.g. from `git describe --tags`
  (`v1.1.0`, or `v1.1.0-3-gabc1234` for builds after a tag), as `-D GATEWAY_VERSION=...`.
- The portal displays the value read from `/api/system` instead of a hardcoded string.
- Until that is in place, update `GATEWAY_VERSION` by hand in the release commit.

**Configuration schema version (to implement):** `system_config.json` and `tag_config.json`
get a `"configVersion"` integer that increases whenever their schema changes, so the firmware
can detect and migrate configuration written by an older major version.

---

## 7. Release artifacts

Binaries for units are built locally from the tag, with the real hotspot key in
`secrets/hotspot_key.txt` (ADR 0020). `firmware.bin` contains that key, so never attach it to a
GitHub Release or upload it anywhere public; keep it with the key backup. The CI `firmware` job
uses a random key per run: it only proves that the code builds, do not flash it on customer units.

The files of a release:

| File | Flash address | Contents |
|---|---|---|
| `bootloader.bin` | `0x0000` | ESP32-S3 second-stage bootloader |
| `partitions.bin` | `0x8000` | Partition table (`default_16MB.csv`) |
| `firmware.bin` | `0x10000` | Application firmware (also used for OTA updates) |
| `littlefs.bin` | per partition table | Web portal and default configuration (**overwrites device config**) |

Name the files with the version, e.g. `mqtt-modbus-gateway-v1.1.0-firmware.bin`, so a
binary can always be traced back to its release.

## 8. Commit messages and changelog

Commit messages follow **Conventional Commits**:

| Prefix | Use for | Typical version effect |
|---|---|---|
| `feat:` | New functionality | MINOR |
| `fix:` | Bug fix | PATCH |
| `feat!:` / `fix!:` or a `BREAKING CHANGE:` footer | Breaking change | MAJOR |
| `docs:`, `ci:`, `chore:`, `refactor:`, `test:`, `perf:` | Everything else | PATCH or none |

Optional scope in brackets: `fix(modbus): decode FLOAT32 using configured word order`.

`CHANGELOG.md` follows the [Keep a Changelog](https://keepachangelog.com) format: an
`## [Unreleased]` section collects entries during development, and each release gets a
dated section (`## [1.1.0] - 2027-01-15`) grouped into Added, Changed, Fixed, Removed and
Security.

---

## 9. Version history

| Version | Date | Branch / tag | Notes |
|---|---|---|---|
| **0.1.0** | 2026-11-17 | `main`, tag `v0.1.0` | Initial import: pinned dependencies, native unit tests, CI, README; core and Nextion modules removed; placeholder credentials |
| 0.2.0-dev | in progress | `develop` | Next development line |
