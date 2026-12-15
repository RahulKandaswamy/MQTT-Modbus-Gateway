---
name: portal-change
description: How to change the gateway web portal (portal/, Vite vanilla-JS SPA built into portal/build/index.html and embedded in the firmware) and keep it in sync with the firmware REST API in web_server.cpp. Use for any portal UI change or REST endpoint change.
---

# Web portal changes

The portal is a Vite vanilla-JS app in `portal/`, built by `vite-plugin-singlefile` into one
file, `portal/build/index.html` (committed). The firmware build embeds it: the pre-script
`portal/embed_portal.py` gzips it into a header in the build directory, and `GET /` serves it
from flash behind HTTP basic auth (`src/web_portal*.cpp`, ADR 0006). It is not on LittleFS.

## Commands

```bash
cd portal
npm ci            # first time / after package-lock changes
npm run dev       # dev server; /api is proxied to GATEWAY_URL (default http://192.168.4.1)
npm run build     # writes portal/build/index.html
```

Develop against a real device without flashing: `$env:GATEWAY_URL="http://<device>"; npm run dev`
(PowerShell). Always commit the rebuilt `portal/build/index.html` with the source change; the
build is byte-reproducible and CI fails if it differs or new files appear in `portal/build`.
The next `pio run` embeds it; Node.js is not needed for firmware builds.

## API in sync

Routes in `src/web_server.cpp` today:

| Method | Path | Used by portal | Notes |
|---|---|---|---|
| GET | `/` | yes | the portal built into the firmware (gzip, `no-cache`) |
| GET | `/api/config` | `main.js`, `api/config.js` | the running system config in the file layout (`web_config_api_get_reply`), 503 if not loaded / no memory; includes passwords (ISS-017) |
| POST | `/api/config` | `main.js` | strict validated atomic save (`config_save_system`); JSON reply 200/400/409/413/500/503 from `web_config_api`; reboot timer only on 200 |
| POST | `/api/upload-tags` | `pages/tags.js` | raw body only (multipart → 415, ADR 0009) → `config_begin/write/commit_tags_upload` via `web_tag_upload`; same replies plus 408 when the body is not received in time |
| POST | `/api/reboot` | `main.js` | reboot timer; 503 if a reboot is already pending |
| POST | `/api/system/normal-boot` | dashboard (safe-mode banner) | 202 + restart in normal mode; 409 when not in safe mode; 503 if a reboot is pending |
| GET | `/api/system` | dashboard, topbar | health JSON, `fwVersion`, plus `config` and `boot` fault objects, `health` (reset record, safe mode incl. `safeMode.configDefaults` / `configDefaultsReason` / `streakLowered`, ADR 0022), `watchdog`, `logDropped`; `wifiStatus` is true only with an IP, `wifiStationDisabled` (shape in README "When configuration is missing or invalid"; built by `src/web_status.cpp`) |
| - | `/api/update` | `api/ota.js` | **missing in firmware**: portal OTA upload is broken |

When adding or changing an endpoint, update this table, the firmware route and the portal
call together. Removing/renaming an endpoint or response field is breaking
(`docs/VERSIONING.md`).

## Rules

- Never render values from the device with `innerHTML` unescaped (tag names come from
  uploaded files).
- Every request handles failure and shows a toast instead of failing silently. `apiGet`
  throws on non-2xx; `apiPost` / `apiUpload` return `{ok, status, body}` and reject only on
  network errors: check `ok` and use `describeFailure` for the message and fault list.
- Never treat a save as done unless the reply is 200 and `rebooting` is not false.
- Show the firmware version from `/api/system`, not a hardcoded string
  (`components/sidebar.js` still hardcodes one).
- Keep the bundle small: no frameworks or large libraries. It is part of the firmware
  image; `pio run` prints the page and gzip size (`Portal: ...`) and the flash usage.
- Values of 0 are valid in several fields (e.g. `txPin`, `keepAlive`): do not use `if (x)`
  to decide whether to fill a field (ISS-037).
- Destructive actions (save + reboot, upload tags, OTA) ask for confirmation.
