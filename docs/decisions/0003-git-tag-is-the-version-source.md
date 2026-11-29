# 0003. Git tag is the single version source

- **Status:** Accepted (not implemented yet: ISS-026)
- **Date:** 2026-11-29 (recorded; policy written with the v0.1.0 release)
- **Related:** ISS-026, ISS-027, `docs/VERSIONING.md` §6

## Context

The version is written by hand in several places (`GATEWAY_VERSION`, portal sidebar,
`portal/package.json`) and they already disagree with each other and with the released tag.

## Decision

The annotated git tag (`vX.Y.Z`) is the only source. Builds inject it from
`git describe --tags` as `-D GATEWAY_VERSION=...` (development builds look like
`v1.1.0-3-gabc1234`). The portal displays the value from `/api/system`.

## Consequences

- Needs a PlatformIO `extra_scripts` step and a CI checkout with tags (`fetch-depth: 0`).
- Until implemented, the release commit sets `GATEWAY_VERSION` by hand (`release` skill).
- The CI release job can check that the tag and the firmware version match.
