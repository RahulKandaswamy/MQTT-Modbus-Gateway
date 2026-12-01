#ifndef WEB_STATUS_H
#define WEB_STATUS_H

/**
 * @file web_status.h
 * @brief Host-testable JSON building for the fault objects of GET /api/system.
 *
 * No Arduino / PsychicHttp / LittleFS dependencies. web_server.cpp reads the
 * status pointers (config_get_status(), system_get_boot_status(),
 * system_boot_is_complete()) and passes them in.
 *
 * Shape (fixed: the portal and other clients rely on it):
 *   "config": { "ok", "fsMounted", "fsFormatted", "system": "file"|"defaults",
 *               "tags": "file"|"defaults", "systemFromBackup",
 *               "tagsFromBackup", "tagsLoaded", "tagsSkipped",
 *               "faultTotal", "faults": [ "<message>", ... ] }
 *   (*FromBackup: the main file was unusable and <file>.bak was loaded.
 *    fsFormatted: the filesystem was unreadable and formatted at this boot,
 *    every config file and backup was erased (ISS-029).)
 *   "boot":   { "complete", "degraded", "recoveryFailed", "faultTotal",
 *               "faults": [ { "step", "status", "skipped", "error" }, ... ] }
 *
 * Strings are copied into the document (bounded by their buffer size, always
 * NUL-terminated) with every byte outside printable ASCII replaced by '?', so
 * the output is valid JSON even if a status buffer were corrupt, and the
 * worst case size is known (WEB_STATUS_JSON_MAX_LEN).
 */

#include <stdbool.h>
#include <stddef.h>

#include <ArduinoJson.h>

#include "config_parse.h"
#include "system_boot.h"
#include "system_err.h"

/* Upper bound of the serialized "config" and "boot" members together
 * (keys, values, the comma between them; not the enclosing braces):
 * 8 config faults of 63 chars that all need escaping, 8 boot faults with
 * 23-char step names that all need escaping, every number at its widest.
 * Measured worst case is 2210 bytes; checked by test_web_status. */
#define WEB_STATUS_JSON_MAX_LEN 2304

/* Fixed name per sys_status_t: SYS_OK "ok", SYS_ERR_FAIL "fail",
 * SYS_ERR_INVALID_PARAM "invalid_param", SYS_ERR_INVALID_STATE
 * "invalid_state", SYS_ERR_NOT_FOUND "not_found", SYS_ERR_NO_MEMORY
 * "no_memory", SYS_ERR_TIMEOUT "timeout", SYS_ERR_BUSY "busy",
 * anything else "unknown". Never NULL. */
const char* web_status_error_name(sys_status_t status);

/* Copies at most dstSize - 1 bytes of src into dst (stops at NUL or after
 * srcSize bytes, so src need not be NUL-terminated), replacing every byte
 * outside printable ASCII (0x20..0x7E) with '?'. dst is always
 * NUL-terminated. No-op if dst is NULL or dstSize is 0; src NULL gives "". */
void web_copy_printable(char* dst, size_t dstSize, const char* src, size_t srcSize);

/* Adds root["config"] built from *cs. cs is written once by config_init()
 * before the web server starts, so it is read without synchronisation.
 * At most CONFIG_MAX_FAULTS messages (faultCount, clamped).
 * No-op if root is null or cs is NULL. */
void web_status_add_config(JsonObject root, const config_status_t* cs);

/* Adds root["boot"] built from *bs. complete must be the value of
 * system_boot_is_complete() read before calling. Follows the system_boot.h
 * reader rule: faultCount is read once with an acquire load and only
 * entries below it (clamped to SYSTEM_MAX_BOOT_FAULTS) are used; flags and
 * faultTotal may be ahead of the list while boot is not complete.
 * No-op if root is null or bs is NULL. */
void web_status_add_boot(JsonObject root, const system_boot_status_t* bs, bool complete);

#endif
