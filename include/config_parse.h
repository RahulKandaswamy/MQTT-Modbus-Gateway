#ifndef CONFIG_PARSE_H
#define CONFIG_PARSE_H

/**
 * @file config_parse.h
 * @brief Host-testable parsing, defaults and validation of the gateway
 *        configuration files (system_config.json, tag_config.json).
 *
 * No Arduino / LittleFS / FreeRTOS dependencies: input is the file content as
 * text, output is plain structs plus a config_status_t. config_service.cpp is
 * the thin adapter that reads the files and converts to the service configs.
 *
 * Rule: bad file content never produces an error code. It produces defaults
 * (whole file or single field), skipped tags and fault messages in the status.
 * That includes running out of memory while parsing: the memory needed grows
 * with the file, so it is a file fault (defaults / 0 tags), not an error.
 * Otherwise the device would restart and re-read the same file forever.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "system_err.h"
#include "tag_types.h"

/* ------------------------------------------------------------------ status */

typedef enum { CONFIG_SOURCE_FILE = 0, CONFIG_SOURCE_DEFAULTS = 1 } config_source_t;

#define CONFIG_MAX_FAULTS 8
#define CONFIG_FAULT_MSG_LEN 64

typedef struct {
  bool fsMounted;
  /* true if the filesystem was corrupt and was formatted at this boot: every
   * config file and backup on it was erased (ISS-029). Always comes with a
   * "LittleFS ..." file-level fault. Not set when a blank partition (first
   * boot) was formatted: nothing was lost. Set by config_mount_fs. */
  bool fsFormatted;
  config_source_t systemSource;
  config_source_t tagsSource;
  uint16_t tagsLoaded;
  uint16_t tagsSkipped;
  /* true if the main file was unusable and <file>.bak was loaded instead
   * (source stays CONFIG_SOURCE_FILE; a file-level "..., backup used" fault
   * says why). Set by config_store_load_system/_tags. */
  bool systemFromBackup;
  bool tagsFromBackup;
  /* true if a file could not be read or parsed for lack of memory (set by
   * config_parse_* and config_store; the content itself may be fine). Saves
   * use it to tell "out of memory" from "file corrupt". */
  bool noMemory;
  uint8_t faultCount;   /* messages stored, <= CONFIG_MAX_FAULTS */
  uint16_t faultTotal;  /* all faults, including ones not stored */
  char faults[CONFIG_MAX_FAULTS][CONFIG_FAULT_MSG_LEN];
} config_status_t;

/* Zeroes the status: fsMounted and fsFormatted false, both sources FILE, no
 * faults. */
void config_status_reset(config_status_t* s);

/* Records one fault (printf-style). Stores it (truncated to
 * CONFIG_FAULT_MSG_LEN - 1 chars, NUL-terminated) while faultCount <
 * CONFIG_MAX_FAULTS; faultTotal always counts (saturates at 65535).
 * Stored faults are also passed to the fault hook, if one is set; faults past
 * the cap are only counted (bounded logging: at most CONFIG_MAX_FAULTS hook
 * calls from this function per status). For file-level faults use
 * config_status_add_file_fault(). */
void config_status_add_fault(config_status_t* s, const char* fmt, ...)
#if defined(__GNUC__)
    __attribute__((format(printf, 2, 3)))
#endif
    ;

/* Records a file-level fault (a whole file unusable, the filesystem missing).
 * File-level faults are never lost: if the list is full, the newest stored
 * field/tag fault is dropped to make room (faultTotal still counts both),
 * and the hook is always called. By convention their messages start with
 * "system_config.json:", "tag_config.json:" or "LittleFS". */
void config_status_add_file_fault(config_status_t* s, const char* fmt, ...)
#if defined(__GNUC__)
    __attribute__((format(printf, 2, 3)))
#endif
    ;

/* True if msg follows the file-level prefix convention above. */
bool config_fault_is_file_level(const char* msg);

/* True if any fault was recorded, defaults were used for a file, or the
 * filesystem was formatted (fsFormatted). */
bool config_has_faults(const config_status_t* s);

/* Optional sink called once per stored fault, at the moment it is recorded
 * (used by config_service to LOG_WARN). NULL disables. Messages never
 * contain configuration values, so no secrets reach it. */
typedef void (*config_fault_hook_t)(const char* msg);
void config_set_fault_hook(config_fault_hook_t hook);
/* Current hook (NULL if none); lets config_store silence it while it parses
 * candidate files and restore it afterwards. */
config_fault_hook_t config_get_fault_hook(void);

/* ------------------------------------------------------------- file checks */

typedef enum {
  CONFIG_FILE_SIZE_EMPTY = 0,     /* 0 bytes: treat like a missing file */
  CONFIG_FILE_SIZE_OK = 1,
  CONFIG_FILE_SIZE_TOO_LARGE = 2  /* > limit: do not read, use defaults */
} config_file_size_t;

config_file_size_t config_check_file_size(size_t size, size_t limit);

/* Caps the memory JSON parsing may use (bytes, 0 = no cap, the default).
 * Exceeding it is reported like any other out-of-memory during parsing.
 * Intended for host tests of that path. The cap is a single global running
 * total, not per document and not thread-safe: use it for one parse at a
 * time. Every parse uses the same malloc-based allocator, which also records
 * real allocation failures; with 0 it adds no per-block header. */
void config_set_parse_memory_limit(size_t maxBytes);

/* ------------------------------------------------------------ system config */

typedef enum {
  CONFIG_SERIAL_8N1 = 0,
  CONFIG_SERIAL_8E1 = 1,
  CONFIG_SERIAL_8O1 = 2,
  CONFIG_SERIAL_8N2 = 3  /* appended: values are never renumbered */
} config_serial_mode_t;

/* Buffer sizes include the terminating NUL. Longer strings in the file are
 * rejected (field default + fault), never truncated. */
#define CONFIG_WIFI_SSID_LEN 33
#define CONFIG_WIFI_PASS_LEN 65
#define CONFIG_MQTT_BROKER_LEN 128
#define CONFIG_MQTT_USER_LEN 65
#define CONFIG_MQTT_PASS_LEN 129
#define CONFIG_MQTT_CLIENT_ID_LEN 65
#define CONFIG_PORTAL_USER_LEN 33
#define CONFIG_PORTAL_PASS_LEN 65

typedef struct {
  char ssid[CONFIG_WIFI_SSID_LEN];
  char password[CONFIG_WIFI_PASS_LEN];
  bool autoReconnect;
  uint32_t reconnectTimeoutMs;  /* >= 1000 */
} config_sys_wifi_t;

typedef struct {
  char broker[CONFIG_MQTT_BROKER_LEN];
  uint16_t port;                /* 1..65535 */
  char username[CONFIG_MQTT_USER_LEN];
  char password[CONFIG_MQTT_PASS_LEN];
  char clientId[CONFIG_MQTT_CLIENT_ID_LEN];
  bool secure;
  /* Parsed, saved and returned by GET /api/config for compatibility, but
   * ignored for the connection: the gateway always connects with a clean
   * session, so commands queued while it was offline are never delivered
   * (ADR 0019). Default true; false only makes mqtt_init log a warning. */
  bool cleanSession;
  bool autoReconnect;
  uint16_t keepAlive;           /* 0..65535 */
} config_sys_mqtt_t;

typedef struct {
  uint32_t baudrate;            /* > 0 */
  config_serial_mode_t serialConfig;
  uint8_t txPin;
  uint8_t rxPin;
  uint16_t timeoutMs;           /* 1..65535 */
} config_sys_modbus_t;

typedef struct {
  config_sys_wifi_t wifi;
  config_sys_mqtt_t mqtt;
  config_sys_modbus_t modbus;
  uint32_t scanIntervalMs;      /* acquisition, > 0 */
  uint32_t publishIntervalMs;   /* publisher, > 0 */
  char portalUsername[CONFIG_PORTAL_USER_LEN];
  char portalPassword[CONFIG_PORTAL_PASS_LEN];
} config_system_t;

/* Fills *out with the built-in defaults. */
void config_system_defaults(config_system_t* out);

/* Parses system_config.json content. text NULL or len 0 = file missing or
 * empty. File-level problems (missing, empty, invalid JSON, root not an
 * object, not enough memory to parse, "string or document too big") -> all
 * defaults, status->systemSource = CONFIG_SOURCE_DEFAULTS, one fault.
 * ArduinoJson's NoMemory sets status->noMemory only if an allocation really
 * failed; otherwise the content cannot be held at all (a string longer than
 * 65535 chars, or on ESP32 more than 65535 values) and is reported as
 * "string or document too big" without noMemory. The same applies to
 * config_parse_tags. Field-level
 * problems (wrong type, out of range, too long, unknown enum) -> default for
 * that field, one fault each.
 * Empty portal credentials (ISS-030: they would disable authentication):
 * if portal.username or portal.password is "", BOTH get the defaults and one
 * fault "system: portal.username empty, defaults used" /
 * "system: portal.password empty, defaults used" /
 * "system: portal credentials empty, defaults used" (both). The result never
 * holds an empty portal username or password.
 * Wi-Fi (ISS-044):
 *  - "wifi.ssid": "" is kept (the station stays off, hotspot only) with the
 *    fault "system: wifi.ssid empty: Wi-Fi station off, hotspot only". A
 *    missing ssid key keeps the default without a fault.
 *  - a wifi.password of 1..7 characters (WPA2 needs 8..63, 64 = hex PSK) is
 *    kept with the fault "system: wifi.password must be empty (open) or 8-64
 *    characters". "" (open network) is valid and is the default.
 *  - wifi.reconnectTimeoutMs must be >= 1000 (else default + out of range).
 * Returns SYS_OK, or SYS_ERR_INVALID_PARAM (out/status NULL). */
sys_status_t config_parse_system(const char* text, size_t len,
                                 config_system_t* out, config_status_t* status);

/* Like config_parse_system, plus one fault "system: missing section <name>"
 * for each of wifi, mqtt, modbus, acquisition, publisher, portal that is
 * absent from the root object, "system: missing <path>" for each of
 * wifi.ssid, mqtt.broker, mqtt.port, portal.username, portal.password that
 * is absent from a present section, and "system: <path> empty" for an empty
 * wifi.ssid, mqtt.broker, portal.username or portal.password (empty portal
 * credentials are reset in *out as in config_parse_system, without a second
 * fault; an empty wifi.ssid gets only "system: wifi.ssid empty", not the
 * boot-time station-off fault). The wifi.password length fault of
 * config_parse_system applies here too and rejects the save.
 * Running out of memory sets status->noMemory (also in config_parse_system
 * and config_parse_tags). Used to validate content before it is SAVED
 * (a save must be complete); boot-time loading stays tolerant and uses
 * config_parse_system. */
sys_status_t config_parse_system_for_save(const char* text, size_t len,
                                          config_system_t* out, config_status_t* status);

/* File-level failure detected outside the parser (file too large, no
 * filesystem, read buffer not allocated): all defaults,
 * systemSource = DEFAULTS, one fault "system_config.json: <reason>, defaults
 * used". Keep `reason` short (<= 28 chars) so the message is not truncated. */
void config_system_fallback(config_system_t* out, config_status_t* status,
                            const char* reason);

/* --------------------------------------------------------------- tag config */

typedef struct {
  tag_config_t* tags;  /* malloc'd array of `count` valid tags, NULL if 0 */
  uint16_t count;
} config_tag_list_t;

/* Parses tag_config.json content into *out (must be empty or freed).
 * File-level problems (missing, empty, invalid JSON, root not an array, not
 * enough memory for the document or the tags) -> 0 tags,
 * status->tagsSource = CONFIG_SOURCE_DEFAULTS, one fault.
 * An invalid tag is skipped (status->tagsSkipped++, one fault naming the tag
 * and the reason); unknown topicType/access/source/wordOrder keep the
 * default with a fault. A missing modbus.quantity is derived from dataType
 * (BOOL/UINT16/INT16 1, UINT32/INT32/FLOAT32 2, STRING 1). A missing or
 * null acceptRetained is false; a non-boolean one skips the tag.
 * tagId and topic are unique among the kept tags: the first tag wins, a later
 * one with the same tagId is skipped with "tag <id>: duplicate tagId,
 * skipped", one with the same topic (exact, case-sensitive) with "tag <id>:
 * duplicate topic, skipped" (tagId reported if both repeat). Zero valid tags
 * is a valid result. Sets status->tagsLoaded = out->count.
 * Strings in out->tags[i] are owned by the list until moved out (set the
 * pointers to NULL after handing them over, e.g. to tag_registry_add()).
 * Returns SYS_OK, or SYS_ERR_INVALID_PARAM (out/status NULL). */
sys_status_t config_parse_tags(const char* text, size_t len,
                               config_tag_list_t* out, config_status_t* status);

/* File-level failure detected outside the parser (see
 * config_system_fallback): frees *out, tagsLoaded = 0,
 * tagsSource = DEFAULTS, one fault "tag_config.json: <reason>, 0 tags".
 * tagsSkipped is left as is. Keep `reason` short (<= 38 chars). */
void config_tags_fallback(config_tag_list_t* out, config_status_t* status,
                          const char* reason);

/* Frees every string still owned by the list and the array; leaves it empty. */
void config_tag_list_free(config_tag_list_t* list);

#endif
