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
 * The only error returned is SYS_ERR_NO_MEMORY (allocation failed); the
 * outputs are still valid (defaults / zero tags) in that case.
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
  config_source_t systemSource;
  config_source_t tagsSource;
  uint16_t tagsLoaded;
  uint16_t tagsSkipped;
  uint8_t faultCount;   /* messages stored, <= CONFIG_MAX_FAULTS */
  uint16_t faultTotal;  /* all faults, including ones not stored */
  char faults[CONFIG_MAX_FAULTS][CONFIG_FAULT_MSG_LEN];
} config_status_t;

/* Zeroes the status: fsMounted false, both sources FILE, no faults. */
void config_status_reset(config_status_t* s);

/* Records one fault (printf-style). Stores it (truncated to
 * CONFIG_FAULT_MSG_LEN - 1 chars, NUL-terminated) while faultCount <
 * CONFIG_MAX_FAULTS; faultTotal always counts (saturates at 65535).
 * Every fault is also passed to the fault hook, if one is set. */
void config_status_add_fault(config_status_t* s, const char* fmt, ...)
#if defined(__GNUC__)
    __attribute__((format(printf, 2, 3)))
#endif
    ;

/* True if any fault was recorded or defaults were used for a file. */
bool config_has_faults(const config_status_t* s);

/* Optional sink called once per fault, at the moment it is recorded
 * (used by config_service to LOG_WARN). NULL disables. Messages never
 * contain configuration values, so no secrets reach it. */
typedef void (*config_fault_hook_t)(const char* msg);
void config_set_fault_hook(config_fault_hook_t hook);

/* ------------------------------------------------------------ system config */

typedef enum {
  CONFIG_SERIAL_8N1 = 0,
  CONFIG_SERIAL_8E1 = 1,
  CONFIG_SERIAL_8O1 = 2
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
  uint32_t reconnectTimeoutMs;  /* > 0 */
} config_sys_wifi_t;

typedef struct {
  char broker[CONFIG_MQTT_BROKER_LEN];
  uint16_t port;                /* 1..65535 */
  char username[CONFIG_MQTT_USER_LEN];
  char password[CONFIG_MQTT_PASS_LEN];
  char clientId[CONFIG_MQTT_CLIENT_ID_LEN];
  bool secure;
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
 * object) -> all defaults, status->systemSource = CONFIG_SOURCE_DEFAULTS,
 * one fault. Field-level problems (wrong type, out of range, too long,
 * unknown enum) -> default for that field, one fault each.
 * Returns SYS_OK, SYS_ERR_NO_MEMORY (defaults used) or SYS_ERR_INVALID_PARAM
 * (out/status NULL). */
sys_status_t config_parse_system(const char* text, size_t len,
                                 config_system_t* out, config_status_t* status);

/* --------------------------------------------------------------- tag config */

typedef struct {
  tag_config_t* tags;  /* malloc'd array of `count` valid tags, NULL if 0 */
  uint16_t count;
} config_tag_list_t;

/* Parses tag_config.json content into *out (must be empty or freed).
 * File-level problems (missing, empty, invalid JSON, root not an array) ->
 * 0 tags, status->tagsSource = CONFIG_SOURCE_DEFAULTS, one fault.
 * An invalid tag is skipped (status->tagsSkipped++, one fault naming the tag
 * and the reason); unknown topicType/access/source/wordOrder keep the
 * default with a fault. Zero valid tags is a valid result.
 * Sets status->tagsLoaded = out->count.
 * Strings in out->tags[i] are owned by the list until moved out (set the
 * pointers to NULL after handing them over, e.g. to tag_registry_add()).
 * Returns SYS_OK, SYS_ERR_NO_MEMORY (list left empty) or
 * SYS_ERR_INVALID_PARAM (out/status NULL). */
sys_status_t config_parse_tags(const char* text, size_t len,
                               config_tag_list_t* out, config_status_t* status);

/* Frees every string still owned by the list and the array; leaves it empty. */
void config_tag_list_free(config_tag_list_t* list);

#endif
