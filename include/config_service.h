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
 * Returns
 *   SYS_OK                 saved; reboot to apply
 *   SYS_ERR_INVALID_PARAM  content rejected (or result NULL): nothing changed
 *   SYS_ERR_FAIL           storage failure: the previous file (or its .bak)
 *                          is still in place and loads at boot
 *   SYS_ERR_BUSY           another save is running (no waiting)
 *   SYS_ERR_INVALID_STATE  config_init() has not run
 * Do not call from more than one task at a time for the same upload; the
 * functions never block. */

/* Saves system_config.json from `text` (len bytes, need not be NUL-terminated,
 * at most CONFIG_SYSTEM_MAX_BYTES). The JSON must contain all sections
 * (wifi, mqtt, modbus, acquisition, publisher, portal) and no invalid field. */
sys_status_t config_save_system(const char* text, size_t len, config_status_t* result);

/* Validates CONFIG_TAGS_TMP_PATH, which the caller has written completely
 * (e.g. streamed from an upload, at most CONFIG_TAGS_MAX_BYTES), and swaps it
 * in as tag_config.json. Any skipped or defaulted tag rejects the file; an
 * empty or missing .tmp is rejected; `[]` (no tags) is valid. */
sys_status_t config_commit_tags_upload(config_status_t* result);

/* Removes CONFIG_TAGS_TMP_PATH (upload aborted or failed). Does nothing while
 * a commit is running; a leftover .tmp is also removed at boot. */
void config_discard_tags_upload(void);

#endif