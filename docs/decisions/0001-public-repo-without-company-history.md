# 0001. Public repo without company history

- **Status:** Accepted
- **Date:** 2026-11-17
- **Related:** `docs/VERSIONING.md` §5

## Context

The firmware started in a private company repository (`upstream`, X-IoT). Its history
contains old credentials (hotspot and portal passwords) and company-internal tags
(`v2.0.0-beta` … `v3.4.2-dev`). Development continues in the owner's own public repository
(`origin`, RahulKandaswamy/MQTT-Modbus-Gateway).

## Decision

`origin/main` starts from one fresh import commit (`7eb25b2`) with credentials replaced by
placeholders; no company history is published. `upstream` stays configured for reading only
(push URL disabled).

## Consequences

- Never push `x-iot-main`, any `upstream/*`-based branch, or the old tags to `origin`
  (no `git push --tags`).
- Real credentials never go into the repo; defaults are placeholders.
- Old history remains available locally for reference only.
