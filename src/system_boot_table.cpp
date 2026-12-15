#include "system_boot_table.h"

/* Boot order as data; see include/system_boot_table.h for the rules.
 * Names are what the portal shows. alert init / alert start are disabled
 * (they would go in the FIELD group, alert start depending on alert init). */
static constexpr boot_step_desc_t kBootTable[] = {
  // RECOVERY: must come up so the device can be reached without USB.
  {BOOT_STEP_LOGGER_INIT,       "logger init",            BOOT_GROUP_RECOVERY, {NULL, NULL}},
  // Boot record + safe-mode decision (ISS-005); before every FIELD step.
  {BOOT_STEP_HEALTH_RECORD,     "health record",          BOOT_GROUP_RECOVERY, {NULL, NULL}},
  // Health monitor (ISS-005): software + hardware watchdogs; runs in safe mode too.
  {BOOT_STEP_MONITOR_START,     "monitor start",          BOOT_GROUP_RECOVERY, {NULL, NULL}},
  {BOOT_STEP_CONFIG_INIT,       "config init",            BOOT_GROUP_RECOVERY, {NULL, NULL}},
  {BOOT_STEP_EVENT_INIT,        "event init",             BOOT_GROUP_RECOVERY, {NULL, NULL}},
  {BOOT_STEP_EVENT_REGISTER,    "event handler register", BOOT_GROUP_RECOVERY, {"event init", NULL}},
  {BOOT_STEP_WIFI_INIT,         "wifi init",              BOOT_GROUP_RECOVERY, {NULL, NULL}},
  {BOOT_STEP_WEB_SERVER_INIT,   "web server init",        BOOT_GROUP_RECOVERY, {NULL, NULL}},
  {BOOT_STEP_WEB_SERVER_START,  "web server start",       BOOT_GROUP_RECOVERY, {"web server init", NULL}},

  // FIELD inits: may fail; the hotspot and portal keep running.
  {BOOT_STEP_TAG_RUNTIME_INIT,  "tag runtime init",       BOOT_GROUP_FIELD,    {NULL, NULL}},
  {BOOT_STEP_MODBUS_INIT,       "modbus init",            BOOT_GROUP_FIELD,    {NULL, NULL}},
  {BOOT_STEP_DISPATCHER_INIT,   "dispatcher init",        BOOT_GROUP_FIELD,    {NULL, NULL}},
  {BOOT_STEP_ACQUISITION_INIT,  "acquisition init",       BOOT_GROUP_FIELD,    {NULL, NULL}},
  {BOOT_STEP_PUBLISHER_INIT,    "publisher init",         BOOT_GROUP_FIELD,    {NULL, NULL}},
  {BOOT_STEP_SUBSCRIBER_INIT,   "subscriber init",        BOOT_GROUP_FIELD,    {NULL, NULL}},
  {BOOT_STEP_MQTT_INIT,         "mqtt init",              BOOT_GROUP_FIELD,    {NULL, NULL}},

  // Supervisor: the only runtime caller of mqtt/publisher/subscriber start/stop.
  {BOOT_STEP_SUPERVISOR_START,  "supervisor start",       BOOT_GROUP_FIELD,    {"event handler register", NULL}},

  // STA connection after mqtt init, so NETWORK_UP finds MQTT initialised.
  {BOOT_STEP_WIFI_START,        "wifi start",             BOOT_GROUP_RECOVERY, {"wifi init", NULL}},

  // FIELD starts.
  {BOOT_STEP_DISPATCHER_START,  "dispatcher start",       BOOT_GROUP_FIELD,    {"dispatcher init", NULL}},
  {BOOT_STEP_ACQUISITION_START, "acquisition start",      BOOT_GROUP_FIELD,    {"acquisition init", "dispatcher start"}},
};

static_assert(sizeof(kBootTable) / sizeof(kBootTable[0]) == BOOT_STEP_COUNT,
              "boot table must have one entry per boot_step_id_t");
static_assert(BOOT_STEP_COUNT <= BOOT_MAX_STEPS,
              "dependencies resolve only within the first BOOT_MAX_STEPS steps");

// ADR 0022 / ISS-042: "config init" asks system_health_defaults_boot() whether
// to skip the configuration files; that flag is published by "health record".
// The runner runs the table in order, so "health record" must come first.
// (Also checked by test_health_record_before_config_init.)
static_assert(kBootTable[BOOT_STEP_HEALTH_RECORD].id == BOOT_STEP_HEALTH_RECORD &&
                  kBootTable[BOOT_STEP_CONFIG_INIT].id == BOOT_STEP_CONFIG_INIT &&
                  BOOT_STEP_HEALTH_RECORD < BOOT_STEP_CONFIG_INIT,
              "\"health record\" must run before \"config init\" (defaults boot flag, ADR 0022)");

const boot_step_desc_t* system_boot_table(size_t* count) {
  if (count != NULL) *count = BOOT_STEP_COUNT;
  return kBootTable;
}
