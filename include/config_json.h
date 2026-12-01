#ifndef CONFIG_JSON_H
#define CONFIG_JSON_H

/**
 * @file config_json.h
 * @brief Host-testable conversion of the running system configuration back
 *        to the system_config.json schema (ISS-029: GET /api/config must
 *        work when no file exists, e.g. after a format).
 *
 * No Arduino / LittleFS / FreeRTOS dependencies (ArduinoJson only).
 */

#include <ArduinoJson.h>

#include "config_parse.h"
#include "system_err.h"

/* Clears obj and writes cfg into it with exactly the system_config.json
 * schema: sections wifi, mqtt, modbus, acquisition, publisher, portal, the
 * same key names, numbers as numbers, booleans as booleans and serialConfig
 * as "SERIAL_8N1" / "SERIAL_8E1" / "SERIAL_8O1" / "SERIAL_8N2" (an unknown
 * value is written as "SERIAL_8N1", the parser's default).
 * Output parsed with config_parse_system gives back cfg with no fault, and
 * passes config_parse_system_for_save if cfg's required strings are not
 * empty. Secrets are included (wifi.password, mqtt.password,
 * portal.password): the caller decides what to mask before sending it.
 * Strings are copied into the document (cfg may change afterwards) and read
 * up to their buffer size even without a NUL.
 * Returns SYS_OK; SYS_ERR_INVALID_PARAM (cfg NULL or obj null);
 * SYS_ERR_NO_MEMORY (the document ran out of memory; obj is incomplete). */
sys_status_t config_system_to_json(const config_system_t* cfg, JsonObject obj);

/* JSON name of a serial mode ("SERIAL_8N1" for unknown values). */
const char* config_serial_mode_name(config_serial_mode_t mode);

#endif
