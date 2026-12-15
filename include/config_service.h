#ifndef CONFIG_SERVICE_H
#define CONFIG_SERVICE_H

#include <Arduino.h>
#include "system_err.h"
#include "wifi_service.h"
#include "mqtt_service.h"
#include "modbus_service.h"
#include "acquisition.h"
#include "publisher.h"
#include "web_server.h"
#include "config_parse.h"  /* config_status_t, config_has_faults() */
#include "config_store.h"  /* CONFIG_*_PATH, CONFIG_*_MAX_BYTES */

/* Mounts LittleFS and loads both config files. The mount never formats
 * silently (config_mount_fs, ISS-029): it is retried once after 100 ms; only
 * a partition without a valid filesystem is formatted, with a file-level
 * fault ("LittleFS empty, formatted (first boot)" for erased flash,
 * otherwise "LittleFS unreadable, formatted (config lost)" and status
 * fsFormatted); any other mount error leaves it untouched and unmounted
 * ("LittleFS mount failed (<error>)"). After a format the files are missing:
 * defaults / 0 tags. After a successful mount a legacy /index.html (portal
 * of older firmware) is removed. A leftover <file>.tmp (an
 * interrupted save) is removed; an unusable file falls back to <file>.bak
 * (status *FromBackup, "..., backup used" fault), then to defaults / 0 tags.
 * Bad or missing file content
 * never fails: defaults are used, invalid tags are skipped and the faults are
 * reported in config_get_status(). Each stored fault (at most
 * CONFIG_MAX_FAULTS) and every file-level fault is logged once with LOG_WARN;
 * the rest is summarised as one "N more faults not stored" line.
 * File-level faults always stay in faults[]. Out of memory caused by a file (read
 * buffer, JSON document, tags, registry) is a file fault too.
 * Returns SYS_OK; SYS_ERR_NO_MEMORY is reserved for fixed-size allocations
 * unrelated to file content (there are none today). All config_get_*()
 * getters return valid data after the call. Idempotent.
 *
 * Defaults boot (system_health_defaults_boot(), ADR 0022 / ISS-042): no
 * configuration file (main, .bak, .tmp, legacy) is opened, read, parsed,
 * renamed or removed. LittleFS is still mounted (so portal saves can repair
 * the files) but never formatted: a failed mount leaves it untouched and
 * unmounted (config_mount_fs_no_format). The system config is the built-in
 * default with no Wi-Fi station (hotspot only, portal login admin/admin), 0
 * tags, both sources CONFIG_SOURCE_DEFAULTS, faults "system_config.json: not
 * read after crashes, defaults used" and "tag_config.json: not read after
 * crashes, 0 tags" (config_store_load_defaults_boot). Saves on this boot do
 * not read the current file either: it is kept unread as <file>.crashed for
 * USB recovery (config_store_set_current_unread); the log says so.
 * Fault build: on a normal boot, aborts just before the first file read if
 * system_fault_crash_config_armed(). */
sys_status_t config_init(void);

/* Load result: FS mount, source of each file, tag counts, fault messages.
 * Valid after config_init(); the pointer stays valid forever. */
const config_status_t* config_get_status(void);

/* The system configuration in use since boot (file, backup or defaults, as
 * config_get_status() says; on a defaults boot the defaults, never the
 * files). Saves do not change it (reboot to apply).
 * Valid after config_init(); the pointer stays valid forever; read-only.
 * Write it as system_config.json with config_system_to_json()
 * (config_json.h), e.g. for GET /api/config when no file exists. */
const config_system_t* config_get_system(void);

const app_wifi_config_t* config_get_wifi(void);
const mqtt_config_t* config_get_mqtt(void);
const modbus_config_t* config_get_modbus(void);
const acquisition_config_t* config_get_acq(void);
const publisher_config_t* config_get_publisher(void);
const portal_config_t* config_get_portal(void);

/* ------------------------------------------------------------------ saving
 * Atomic, validated saves (ISS-002; sequence in config_store.h): write .tmp,
 * read back and validate strictly, keep the last usable file as .bak, rename
 * .tmp over the file. A save never changes the running configuration or
 * config_get_status(); reboot to apply it.
 *
 * *result (required) is reset and describes the outcome: on rejection the
 * reasons (at most CONFIG_MAX_FAULTS stored, faultTotal counts all), on
 * failure one file-level fault naming the step. Messages never contain
 * configuration values. The outcome is logged once.
 *
 * Return codes of config_save_system and config_commit_tags_upload:
 *   SYS_OK                 saved; reboot to apply
 *   SYS_ERR_INVALID_PARAM  content rejected (reasons in *result), or result
 *                          NULL (nothing recorded): nothing changed
 *   SYS_ERR_NO_MEMORY      not enough memory to validate the new file or to
 *                          check the current one; the content was NOT judged
 *                          and nothing changed (retry later / after reboot)
 *   SYS_ERR_FAIL           storage failure: the previous file (or its .bak)
 *                          is still in place and loads at boot
 *   SYS_ERR_BUSY           another save or a tag upload that is not abandoned
 *                          is running (no waiting); config_save_system only
 *   SYS_ERR_INVALID_STATE  config_init() has not run (save), or uploadId is
 *                          not the current upload (commit)
 *
 * One save at a time: saves and tag uploads share one lock, taken without
 * waiting. None of these functions blocks on another task. */

/* Saves system_config.json from `text` (len bytes, need not be NUL-terminated,
 * at most CONFIG_SYSTEM_MAX_BYTES), in one call (takes and releases the lock).
 * The JSON must contain all sections (wifi, mqtt, modbus, acquisition,
 * publisher, portal), a non-empty wifi.ssid, mqtt.broker, portal.username and
 * portal.password, an mqtt.port, and no invalid field. */
sys_status_t config_save_system(const char* text, size_t len, config_status_t* result);

/* Tag upload, streamed into CONFIG_TAGS_TMP_PATH:
 *   config_begin_tags_upload(&id) -> config_tags_upload_write(id, ...) per
 *   chunk -> config_commit_tags_upload(id, ...) or config_discard_tags_upload(id).
 * One task owns the upload from begin to commit/discard (the httpd task) and
 * passes the id it got from begin to every call. The lock is held for the
 * whole upload: config_save_system and a second begin return SYS_ERR_BUSY.
 *
 * Abandoned uploads: an upload with no begin/write/commit/discard activity
 * for CONFIG_UPLOAD_STALE_MS (30 s, millis(), wrap-safe) is abandoned (e.g.
 * the client disconnected and no discard came). The next config_save_system
 * or config_begin_tags_upload discards it (removes the .tmp, logs "Abandoned
 * tag upload discarded") and proceeds; before that they return SYS_ERR_BUSY.
 * An upload is never reclaimed while one of its calls is running. After a
 * reclaim, every call with the old id returns SYS_ERR_INVALID_STATE.
 * Still call commit or discard when the upload ends; the timeout is only the
 * safety net. */

/* Takes the lock (reclaiming an abandoned upload), removes a stale .tmp,
 * creates an empty .tmp and sets *uploadId (never 0; 0 on failure).
 * SYS_OK; SYS_ERR_BUSY (a save, or an upload that is not abandoned);
 * SYS_ERR_FAIL (no filesystem, cannot create .tmp; lock released);
 * SYS_ERR_INVALID_STATE (no config_init); SYS_ERR_INVALID_PARAM (NULL). */
sys_status_t config_begin_tags_upload(uint32_t* uploadId);

/* Appends one chunk. SYS_OK; SYS_ERR_INVALID_STATE (uploadId is not the
 * current upload: never begun, ended, or reclaimed); SYS_ERR_INVALID_PARAM
 * (total would exceed CONFIG_TAGS_MAX_BYTES, or data NULL with len > 0);
 * SYS_ERR_FAIL (short write). The size and write errors are sticky: stop
 * sending and call commit (which then returns that error with a reason and
 * removes the .tmp) or discard. */
sys_status_t config_tags_upload_write(uint32_t uploadId, const uint8_t* data, size_t len);

/* Ends the upload: closes the .tmp, validates it strictly and swaps it in as
 * tag_config.json (return codes above). Any skipped or defaulted tag rejects
 * the file; an empty upload is rejected; `[]` (no tags) is valid. A refused
 * oversized chunk gives SYS_ERR_INVALID_PARAM ("larger than ..."), a write
 * error SYS_ERR_FAIL. Releases the lock in every case except
 * SYS_ERR_INVALID_STATE (uploadId not current; "upload not active" fault in
 * *result) and result NULL (upload still open: call again or discard). */
sys_status_t config_commit_tags_upload(uint32_t uploadId, config_status_t* result);

/* Ends the upload without saving: closes and removes the .tmp, releases the
 * lock. SYS_OK, or SYS_ERR_INVALID_STATE if uploadId is not the current
 * upload. A leftover .tmp is also removed at boot. */
sys_status_t config_discard_tags_upload(uint32_t uploadId);

#endif