---
name: portal-change
description: How to change the gateway web portal (portal/, Vite vanilla-JS SPA built into data/index.html) and keep it in sync with the firmware REST API in web_server.cpp. Use for any portal UI change or REST endpoint change.
---

# Web portal changes

The portal is a Vite vanilla-JS app in `portal/`, built by `vite-plugin-singlefile` into one
file, `data/index.html`, which goes into the LittleFS image and is served by
`src/web_server.cpp` behind HTTP basic auth.

## Commands

```bash
cd portal
npm ci            # first time / after package-lock changes
npm run dev       # dev server; API calls need a device (or a mock)
npm run build     # writes ../data/index.html
```

Always commit the rebuilt `data/index.html` with the source change. CI rebuilds it and
fails if `git diff --ignore-all-space -- data/index.html` is not empty.

## API in sync

Routes in `src/web_server.cpp` today:

| Method | Path | Used by portal | Notes |
|---|---|---|---|
| GET | `/` | yes | serves `/index.html` |
| GET | `/api/config` | `main.js`, `api/config.js` | returns the loaded system config (`.bak` if that was used) as-is (includes passwords: ISS-017) |
| POST | `/api/config` | `main.js` | strict validated atomic save (`config_save_system`); JSON reply 200/400/409/413/500/503 from `web_config_api`; reboot timer only on 200 |
| POST | `/api/upload-tags` | `pages/tags.js` | raw body (portal) or multipart (curl) → `config_begin/write/commit_tags_upload` via `web_tag_upload`; same replies; only the raw path recovers from a disconnect (ISS-034) |
| POST | `/api/reboot` | `main.js` | reboot timer; 503 if a reboot is already pending |
| GET | `/api/system` | dashboard, topbar | health JSON, `fwVersion`, plus `config` and `boot` fault objects (shape in README "When configuration is missing or invalid"; built by `src/web_status.cpp`) |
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
- Keep the bundle small: no frameworks or large libraries; check the size of
  `data/index.html` after building (it shares LittleFS with config files).
- Destructive actions (save + reboot, upload tags, OTA) ask for confirmation.
