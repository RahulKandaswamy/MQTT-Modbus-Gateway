#ifndef WEB_STATUS_H
#define WEB_STATUS_H

/**
 * @file web_status.h
 * @brief Host-testable JSON building for GET /api/system (Wi-Fi members,
 *        fault, health and watchdog objects) and the decision of
 *        POST /api/system/normal-boot.
 *
 * No Arduino / PsychicHttp / LittleFS / ESP-IDF dependencies. web_server.cpp
 * reads the status (wifi_get_connection_state(), wifi_station_disabled(),
 * WiFi.localIP() / WiFi.RSSI(), config_get_status(), system_get_boot_status(),
 * system_boot_is_complete(), system_health_get(), system_monitor_get_status(),
 * logger_dropped_count(), the uptime) and passes plain copies in.
 *
 * Shape (fixed: the portal and other clients rely on it; additions only):
 *   "wifiStatus", "wifiStateCode", "wifiStationDisabled", "ipAddress",
 *   "rssi"   (top-level members; see web_status_add_wifi)
 *   "config": { "ok", "fsMounted", "fsFormatted", "system": "file"|"defaults",
 *               "tags": "file"|"defaults", "systemFromBackup",
 *               "tagsFromBackup", "tagsLoaded", "tagsSkipped",
 *               "faultTotal", "faults": [ "<message>", ... ] }
 *   (*FromBackup: the main file was unusable and <file>.bak was loaded.
 *    fsFormatted: the filesystem was unreadable and formatted at this boot,
 *    every config file and backup was erased (ISS-029).)
 *   "boot":   { "complete", "degraded", "recoveryFailed", "faultTotal",
 *               "safeMode", "notRunTotal",
 *               "faults": [ { "step", "status", "skipped", "error" }, ... ] }
 *   (safeMode / notRunTotal: the boot runner's field gate kept notRunTotal
 *    FIELD steps from running. The authoritative safe-mode state is
 *    health.safeMode.)
 *   "health": { "initialized", "resetReason", "resetClass",
 *               "restartNote": { "cause", "detail", "uptimeS" }   (only if a
 *                              valid note was read at this boot),
 *               "bootCount", "crashCount", "brownoutCount", "crashStreak",
 *               "lastCrash": { "reason", "cause", "detail", "description",
 *                              "uptimeS", "boot" }   (only if crashCount > 0),
 *               "safeMode": { "active", "reason", "retryInS",
 *                             "configDefaults", "configDefaultsReason",
 *                             "streakLowered" },
 *               "stable", "storageOk", "storageErr" (only if !storageOk),
 *               "recordReset" }
 *   (ISS-005, system_health.h. Names are the system_*_name() strings.
 *    Before system_health_boot() ran: { "initialized": false } only.
 *    safeMode.reason is "" and retryInS 0 when not active; retryInS is the
 *    time left until the automatic normal attempt, rounded up, >= 0.
 *    configDefaults (ADR 0022, ISS-042): this boot runs on built-in defaults,
 *    the configuration files were not read, so /api/config and the portal
 *    forms show defaults and a save replaces the saved files.
 *    configDefaultsReason: system_health_defaults_reason(crashStreak) when
 *    configDefaults, else "". streakLowered: first boot after a defaults
 *    boot, trying the files again with the crash streak lowered to 3 (normal
 *    mode, so it may be true while active is false).)
 *   "watchdog": { "running", "hwWdtOk", "hwWdtTimeoutS", "idle1Watched",
 *                 "watchCount", "stackMinFreeBytes" }   (system_monitor.h)
 *   "logDropped": <log lines dropped since boot, logger busy>
 *
 * Strings are copied into the document (bounded by their buffer size, always
 * NUL-terminated) with every byte outside printable ASCII replaced by '?', so
 * the output is valid JSON even if a status buffer were corrupt, and the
 * worst case size is known (WEB_STATUS_JSON_MAX_LEN,
 * WEB_STATUS_HEALTH_JSON_MAX_LEN).
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <ArduinoJson.h>

#include "config_parse.h"
#include "system_boot.h"
#include "system_err.h"
#include "system_health.h"
#include "system_monitor.h"
#include "wifi_fsm.h"

/* Upper bound of the serialized Wi-Fi members (web_status_add_wifi) together,
 * including one comma that joins them to the other members (not the enclosing
 * braces): any state code at its widest (int), the longest ipAddress text,
 * rssi -128. Measured worst case is 109 bytes; checked by test_web_status. */
#define WEB_STATUS_WIFI_JSON_MAX_LEN 128

/* Upper bound of the serialized "config" and "boot" members together
 * (keys, values, the comma between them; not the enclosing braces):
 * 8 config faults of 63 chars that all need escaping, 8 boot faults with
 * 23-char step names that all need escaping, every number at its widest.
 * Measured worst case is 2245 bytes; checked by test_web_status. */
#define WEB_STATUS_JSON_MAX_LEN 2304

/* Upper bound of the serialized "health", "watchdog" and "logDropped"
 * members together, including the comma that joins them to the members
 * above (not the enclosing braces): every string at its buffer length made of
 * characters that all need escaping ('"', 2 bytes each), the longest names,
 * every number at its widest, configDefaultsReason for crash streak 255 (ADR
 * 0022). Measured worst case is 1186 bytes; checked by test_web_status. */
#define WEB_STATUS_HEALTH_JSON_MAX_LEN 1280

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

/* Wi-Fi station status, read by web_server.cpp (ISS-044). */
typedef struct {
  connection_state_t state;  /* wifi_get_connection_state() */
  bool stationDisabled;      /* wifi_station_disabled(): empty SSID, hotspot only */
  uint8_t ip[4];             /* WiFi.localIP() octets, first octet in ip[0]; read
                                in GOT_IP only (else ignored) */
  int8_t rssi;               /* WiFi.RSSI(); read in GOT_IP and CONNECTED only */
} web_wifi_status_t;

/* Adds the top-level Wi-Fi members of /api/system from *w:
 *   "wifiStatus":          true only in GOT_IP (the state machine, not
 *                          WiFi.isConnected(), which stays true after an
 *                          AUTH_EXPIRE disconnect in Arduino-ESP32 2.0.17)
 *   "wifiStateCode":       (int)state, 150..154 (wifi_fsm.h)
 *   "wifiStationDisabled": stationDisabled
 *   "ipAddress":           GOT_IP: "a.b.c.d" from ip; CONNECTED:
 *                          "Acquiring IP..."; any other state: "0.0.0.0"
 *   "rssi":                only in GOT_IP and CONNECTED
 * No-op if root is null or w is NULL. */
void web_status_add_wifi(JsonObject root, const web_wifi_status_t* w);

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

/* Adds root["health"] built from *h (a copy from system_health_get()).
 * uptimeMs: milliseconds since this boot (the clock system_health_tick()
 * gets), for safeMode.retryInS. No-op if root is null or h is NULL. */
void web_status_add_health(JsonObject root, const system_health_snapshot_t* h, uint64_t uptimeMs);

/* Adds root["watchdog"] built from *m (a copy from
 * system_monitor_get_status()) and root["logDropped"] = logDropped
 * (logger_dropped_count()). m NULL: only logDropped. No-op if root is null. */
void web_status_add_watchdog(JsonObject root, const system_monitor_status_t* m,
                             uint32_t logDropped);

/* Seconds until the automatic normal-boot attempt of safe mode
 * (SYSTEM_SAFE_MODE_RETRY_MS of uptime), rounded up; 0 once it is due. */
uint32_t web_status_safe_mode_retry_in_s(uint64_t uptimeMs);

/* ------------------------------------------- POST /api/system/normal-boot
 *
 * Restarts a gateway in safe mode for one normal attempt (restart cause
 * SYSTEM_RESTART_USER_NORMAL_BOOT), from the web reboot timer.
 *
 * web_status_normal_boot_gate(): what to do with the request.
 *   reboot pending  -> 503 {"status":"error","message":"Device is rebooting"}
 *                      (as every other POST while a reboot is pending)
 *   not safe mode   -> 409 {"status":"error","error":"not in safe mode",
 *                           "message":"Not in safe mode: use Reboot instead"}
 *   otherwise       -> 0: schedule the reboot, then reply with
 *                      web_status_normal_boot_reply().
 * web_status_normal_boot_reply(): scheduled -> 202
 *   {"status":"ok","rebooting":true,"message":"Restarting in normal mode..."};
 *   not scheduled -> 500 {"status":"error","rebooting":false,
 *                         "message":"Reboot could not be scheduled"}.
 * The body is written to out (NUL-terminated; "" if it does not fit; may be
 * NULL). WEB_STATUS_NORMAL_BOOT_JSON_MAX_LEN bytes are always enough. */
#define WEB_STATUS_NORMAL_BOOT_JSON_MAX_LEN 112
int web_status_normal_boot_gate(bool rebootPending, bool safeMode, char* out, size_t outSize);
int web_status_normal_boot_reply(bool scheduled, char* out, size_t outSize);

#endif
