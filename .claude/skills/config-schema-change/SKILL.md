---
name: config-schema-change
description: Checklist for changing the gateway configuration - system_config.json or tag_config.json fields, defaults, validation, parsing in config_service, the portal forms, migration and versioning. Use whenever a config field or tag field is added, renamed, removed or reinterpreted.
---

# Changing the configuration schema

Configuration lives on LittleFS and survives firmware updates (OTA replaces only the app).
A firmware that cannot read the config already on a device bricks that device remotely.

## Where the schema lives

| Piece | File |
|---|---|
| Default system config shipped in the FS image | `data/system_config.json` |
| Default tag list shipped in the FS image | `data/tag_config.json` (`[]`, no tags) |
| Example tag list | `tags.json` |
| Parsing, defaults, validation (host-tested) | `src/config_parse.cpp`, `include/config_parse.h`, tests in `test/test_config_parse/` |
| File reading, size limits, LittleFS, registry hand-over | `src/config_service.cpp` |
| Fault reporting to users | `config_get_status()` → `/api/system` `config` object (`src/web_status.cpp`) |
| Structs the services consume | `include/*_service.h`, `include/tag_registry.h`, `include/tag_types.h` |
| Portal forms | `portal/src/pages/*.js`, `portal/src/main.js` (load/save) |
| Save endpoint | `POST /api/config`, `POST /api/upload-tags` in `src/web_server.cpp` |
| User docs | `README.md` → Configuration |

A schema change usually spans config, web and the consuming module. A module agent owns
only its part; list the other parts in its report so they can be done in the same release.

## Checklist

1. **Classify** (`docs/VERSIONING.md`): new optional field with a safe default = feature;
   rename/remove/change meaning or unit = breaking.
2. **Default**: every field has a default in `config_system_defaults()` (`config_parse.cpp`) that is safe on real
   hardware (no output switched on, conservative timeouts, no broadcast slave ID).
3. **Validate** after parsing: type, range, string length, enum spelling, cross-field rules
   (tag `quantity` matches `dataType`, unique `tagId`, unique `topic`, slave 1..247,
   FC fits access). Invalid optional field → default + warning. Invalid tag → skip that tag
   + warning. Never fail boot.
4. **configVersion**: once introduced, bump the integer for every schema change and add a
   migration step `vN → vN+1` that runs at load time. A config with a newer version than
   the firmware knows is loaded best-effort and flagged.
5. **Write safely**: done by `src/config_store.cpp` (tmp → validate → `.bak` → rename;
   boot falls back to `.bak`). Saves are STRICT (any fault rejects; `config_parse_system_for_save`
   adds required sections/fields), boot is TOLERANT. A new field needs both: a boot default
   and, if it has no safe default, a save-time "required" check. Every new fault text must
   end in one of the outcome suffixes `strip_outcome` removes, and needs an exact-text test.
   Exceptions: a boot-only fault, and a fault that states no outcome because the value is kept
   (e.g. "wifi.password must be empty (open) or 8-64 characters"); never add a suffix to those.
6. **Secrets**: password fields are write-only through the API (GET returns them masked or
   empty; an empty value on POST means "unchanged"). Exception: `wifi.password` "" means an
   open network (ISS-044), so for it "unchanged" must be a missing key or `null` (ISS-017).
7. **Portal**: form field, client-side validation (`portal/src/utils/validation.js`),
   rebuild `portal/build/index.html` (`portal-change` skill). If the field is part of the
   system config, also extend `config_system_to_json()` (`src/config_json.cpp`), which
   `GET /api/config` uses, and its round-trip test.
8. **Docs**: README Configuration section; CHANGELOG entry.
9. **Tests**: host tests for parsing and validation with valid, missing, wrong-type and
   out-of-range input, plus a config written by the previous version.
