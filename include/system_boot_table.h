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
 *  - logger first, then "health record" (ISS-005: counts the boot, classifies
 *    the previous reset and decides safe mode), then config (which asks
 *    system_health_defaults_boot() whether to skip the configuration files,
 *    ADR 0022; pinned by a static_assert in the table), then the event
 *    loop and the app handler. "health record" is RECOVERY, depends on
 *    nothing, always succeeds, and comes before every FIELD step: in safe mode
 *    main.cpp's field gate keeps every FIELD step from running
 *    (system_boot_run_gated), so only the RECOVERY steps (hotspot, portal,
 *    Wi-Fi station) come up.
 *  - "monitor start" (ISS-005) right after "health record": the health
 *    monitor task (software watchdogs, hardware task watchdog, stable /
 *    safe-mode retry timing). RECOVERY, so it also runs in safe mode (which
 *    needs its 60 min retry); depends on nothing and nothing depends on it, so
 *    its failure is recorded but skips no other step. Before "config init", so
 *    the boot watchdog entry is checked during the config load / format.
 *  - "wifi init" brings up the setup hotspot (SoftAP); "web server start"
 *    follows, so the portal is reachable before any field service runs.
 *  - "wifi start" (STA connection FSM) comes after every FIELD init, in
 *    particular "mqtt init", so the supervisor never sees an uninitialised
 *    service while the network is already up. (It re-reads every module state
 *    on each pass, so a late init would still be picked up; only a misleading
 *    "not initialised" warning would remain.) It stays in the RECOVERY group
 *    and depends on nothing in the FIELD group, so no field failure can stop it.
 *  - "supervisor start" (FIELD) comes after the publisher/subscriber/mqtt
 *    inits and before "wifi start". The supervisor task is the only runtime
 *    caller of their start/stop (ADR 0010). It reads facts that the event
 *    handler records from "event handler register" on (level-triggered), so
 *    no NETWORK_UP can be missed whatever the order; running it first only
 *    avoids a tick of delay and "not initialised" reports during boot. Its
 *    failure leaves MQTT down but never touches the hotspot or portal.
 */

#include <stddef.h>

#include "system_boot.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Index into the table == id (checked by the host tests). */
typedef enum {
  BOOT_STEP_LOGGER_INIT = 0,
  BOOT_STEP_HEALTH_RECORD,
  BOOT_STEP_MONITOR_START,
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
  BOOT_STEP_SUPERVISOR_START,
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
