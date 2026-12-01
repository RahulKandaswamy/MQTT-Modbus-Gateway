# 0006. Web portal built into the firmware

- **Status:** Accepted
- **Date:** 2026-12-01
- **Related:** ISS-029, ISS-018, FEAT-008, ADR 0002, ADR 0004

## Context

The portal (`portal/`, built by Vite into one `index.html`) was stored on LittleFS next to
the configuration files and served from there. Consequences:

- A corrupt LittleFS partition is reformatted at boot, which erases the portal page too
  (ISS-029): the device is up but has no UI, and recovery needs USB (`uploadfs`).
- Updating the portal meant `uploadfs`, which also overwrites the device configuration.
- Firmware and portal could be out of step (e.g. the portal calling `/api/update`, which
  the firmware does not have, ISS-018), although ADR 0002 releases them as one version.

The portal is about 48 KB (about 13 KB gzip); the firmware uses about 16% of its 6.5 MB
app partition.

## Decision

The built portal is compiled into the firmware image, gzip-compressed, and `GET /` always
serves this built-in copy. LittleFS holds only configuration (`system_config.json`,
`tag_config.json` and their `.bak`). The firmware build uses the committed portal build
output, so building firmware does not need Node.js. For portal development, `npm run dev`
proxies `/api/*` to a real device, so pages can be developed without flashing.

## Consequences

- The portal survives any filesystem problem; firmware and portal always match.
- A portal change ships as a firmware build (USB upload today, OTA once FEAT-008 exists);
  `uploadfs` is only needed to replace configuration.
- The portal build output must be rebuilt and committed with every portal change (as
  before); CI checks it is not stale.
- A developer override (serving a LittleFS `index.html` instead of the built-in one) is not
  part of this decision; add it only if the dev proxy is not enough.
