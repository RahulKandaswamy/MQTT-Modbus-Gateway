#ifndef SYSTEM_BOOT_TABLE_H
#define SYSTEM_BOOT_TABLE_H

/**
 * @file system_boot_table.h
 * @brief The gateway's boot order as data (names, groups, dependencies),
 *        without function pointers, so the real order is host-tested.
 *
 * main.cpp binds each descriptor to its init/start function by id
 * (boot_step_id_t) and runs the result with system_boot_run().
 *
 * Ordering rules (test/test_system_boot_table):
 *  - logger first, then config, then the event loop and the app handler.
 *  - "wifi init" brings up the setup hotspot (SoftAP); "web server start"
 *    follows, so the portal is reachable before any field service runs.
 *  - "wifi start" (STA connection FSM) comes after every FIELD init, in
 *    particular "mqtt init": APP_EVENT_NETWORK_UP is posted once per
 *    connection and its handler calls mqtt_start(), which fails if MQTT is
 *    not initialised yet. It stays in the RECOVERY group and depends on
 *    nothing in the FIELD group, so no field failure can stop it.
 */

#include <stddef.h>

#include "system_boot.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Index into the table == id (checked by the host tests). */
typedef enum {
  BOOT_STEP_LOGGER_INIT = 0,
  BOOT_STEP_CONFIG_INIT,
  BOOT_STEP_EVENT_INIT,
  BOOT_STEP_EVENT_REGISTER,
  BOOT_STEP_WIFI_INIT,
  BOOT_STEP_WEB_SERVER_INIT,
  BOOT_STEP_WEB_SERVER_START,
  BOOT_STEP_TAG_RUNTIME_INIT,
  BOOT_STEP_MODBUS_INIT,
  BOOT_STEP_DISPATCHER_INIT,
  BOOT_STEP_ACQUISITION_INIT,
  BOOT_STEP_PUBLISHER_INIT,
  BOOT_STEP_SUBSCRIBER_INIT,
  BOOT_STEP_MQTT_INIT,
  BOOT_STEP_WIFI_START,
  BOOT_STEP_DISPATCHER_START,
  BOOT_STEP_ACQUISITION_START,
  BOOT_STEP_COUNT
} boot_step_id_t;

typedef struct {
  boot_step_id_t id;
  const char* name;                     /* < SYSTEM_BOOT_STEP_NAME_LEN chars, unique */
  boot_group_t group;
  const char* dependsOn[BOOT_MAX_DEPS]; /* names of earlier steps, NULL = none */
} boot_step_desc_t;

/* The boot table in run order. Never NULL; *count (if count != NULL) is set
 * to BOOT_STEP_COUNT. Entry i has id i. */
const boot_step_desc_t* system_boot_table(size_t* count);

#ifdef __cplusplus
}
#endif

#endif
