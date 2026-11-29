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

/* Mounts LittleFS and loads both config files. Bad or missing file content
 * never fails: defaults are used, invalid tags are skipped and the faults are
 * reported in config_get_status() (each one also logged once with LOG_WARN).
 * Returns SYS_OK, or SYS_ERR_NO_MEMORY if an allocation failed; even then all
 * config_get_*() getters return valid (default) data. Idempotent. */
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

#endif