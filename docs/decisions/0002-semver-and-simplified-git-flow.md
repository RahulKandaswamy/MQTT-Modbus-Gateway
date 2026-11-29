# 0002. SemVer and simplified Git Flow

- **Status:** Accepted
- **Date:** 2026-11-29 (recorded; policy written with the v0.1.0 release)
- **Related:** `docs/VERSIONING.md`

## Context

Firmware runs on deployed devices whose configs, MQTT integrations and flash layout must
keep working across updates. Firmware, portal and LittleFS image are built together.

## Decision

One version number for firmware, portal and filesystem image, following Semantic Versioning
with the public interfaces defined in `docs/VERSIONING.md` (config schemas, MQTT contract,
REST API, flash layout, hardware defaults). Branching: `main` (released, tagged),
`develop` (integration), short-lived `feature/ fix/ chore/ docs/ release/ hotfix/`
branches, pull requests only. Stay on `0.x` until Phase 1 reliability work passes hardware
testing, then release `v1.0.0`.

## Consequences

- Every interface change needs a version classification and a CHANGELOG entry.
- Conventional Commits make the classification visible in history.
- The full policy lives in `docs/VERSIONING.md`; this ADR only records the decision.
