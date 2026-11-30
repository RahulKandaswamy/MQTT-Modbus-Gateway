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

/* Mounts LittleFS and loads both config files. A leftover <file>.tmp (an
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
 * getters return valid data after the call. Idempotent. */
sys_status_t config_init(void);

/* Load result: FS mount, source of each file, tag counts, fault messages.
 * Valid after config_init(); the pointer stays valid forever. */
const config_status_t* config_get_status(void);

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
 *   SYS_ERR_BUSY           another save or a tag upload is running (no
 *                          waiting); config_save_system only
 *   SYS_ERR_INVALID_STATE  config_init() has not run (save), or no tag upload
 *                          was begun (commit)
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
 *   config_begin_tags_upload()  -> config_tags_upload_write() per chunk
 *   -> config_commit_tags_upload() or config_discard_tags_upload().
 * ONE task owns the upload from begin to commit/discard (the httpd task);
 * calls from other tasks in between are not supported. The lock is held for
 * the whole upload, so config_save_system and a second begin return
 * SYS_ERR_BUSY until it ends. Every begin must be ended by exactly one
 * commit or discard (also when the client disconnects), or saves stay
 * blocked until reboot. */

/* Takes the lock, removes a stale .tmp, creates an empty .tmp.
 * SYS_OK; SYS_ERR_BUSY (save/upload running); SYS_ERR_FAIL (no filesystem,
 * cannot create .tmp; lock released); SYS_ERR_INVALID_STATE (no config_init). */
sys_status_t config_begin_tags_upload(void);

/* Appends one chunk. SYS_OK; SYS_ERR_INVALID_STATE (no upload begun);
 * SYS_ERR_INVALID_PARAM (total would exceed CONFIG_TAGS_MAX_BYTES, or data
 * NULL with len > 0); SYS_ERR_FAIL (short write). The first two errors after
 * a begin are sticky: stop sending and call commit (which then returns that
 * error with a reason and removes the .tmp) or discard. */
sys_status_t config_tags_upload_write(const uint8_t* data, size_t len);

/* Ends the upload: closes the .tmp, validates it strictly and swaps it in as
 * tag_config.json (return codes above). Any skipped or defaulted tag rejects
 * the file; an empty upload is rejected; `[]` (no tags) is valid. A refused
 * oversized chunk gives SYS_ERR_INVALID_PARAM ("larger than ..."), a write
 * error SYS_ERR_FAIL. Releases the lock in every case except
 * SYS_ERR_INVALID_STATE (no upload begun) and result NULL (upload still
 * open: call again with a result, or discard). */
sys_status_t config_commit_tags_upload(config_status_t* result);

/* Ends the upload without saving: closes and removes the .tmp, releases the
 * lock. SYS_OK, or SYS_ERR_INVALID_STATE if no upload was begun. A leftover
 * .tmp is also removed at boot. */
sys_status_t config_discard_tags_upload(void);

#endif