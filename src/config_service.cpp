#include "config_service.h"
#include <LittleFS.h>
#include <stdlib.h>
#include <string.h>
#include "config_parse.h"
#include "tag_registry.h"
#include "logger.h"

#define MODULE "CONFIG"

#define SYSTEM_CONFIG_PATH "/system_config.json"
#define TAG_CONFIG_PATH "/tag_config.json"
// Larger files are treated as invalid content (defaults + fault).
#define SYSTEM_CONFIG_MAX_BYTES (16u * 1024u)
#define TAG_CONFIG_MAX_BYTES (256u * 1024u)

// Parsed system config; the string fields of the service configs below point
// into it, so it must live forever (static).
static config_system_t gSystem;
static config_status_t gStatus;

static app_wifi_config_t gWifiConfig;
static mqtt_config_t gMqttConfig;
static modbus_config_t gModbusConfig;
static acquisition_config_t gAcqConfig;
static publisher_config_t gPubConfig;
static portal_config_t gPortalConfig;

static bool gConfigLoaded = false;
static sys_status_t gInitResult = SYS_OK;

static void log_fault(const char* msg) { LOG_WARN(MODULE, "%s", msg); }

static uint32_t to_arduino_serial(config_serial_mode_t mode) {
  switch (mode) {
    case CONFIG_SERIAL_8E1: return SERIAL_8E1;
    case CONFIG_SERIAL_8O1: return SERIAL_8O1;
    case CONFIG_SERIAL_8N1:
    default: return SERIAL_8N1;
  }
}

static void apply_system_config(void) {
  memset(&gWifiConfig, 0, sizeof(gWifiConfig));
  gWifiConfig.ssid = gSystem.wifi.ssid;
  gWifiConfig.password = gSystem.wifi.password;
  gWifiConfig.autoReconnect = gSystem.wifi.autoReconnect;
  gWifiConfig.reconnectTimeoutMs = gSystem.wifi.reconnectTimeoutMs;

  memset(&gMqttConfig, 0, sizeof(gMqttConfig));
  gMqttConfig.broker = gSystem.mqtt.broker;
  gMqttConfig.port = gSystem.mqtt.port;
  gMqttConfig.username = gSystem.mqtt.username;
  gMqttConfig.password = gSystem.mqtt.password;
  gMqttConfig.clientId = gSystem.mqtt.clientId;
  gMqttConfig.secure = gSystem.mqtt.secure;
  gMqttConfig.caCert = NULL;
  gMqttConfig.cleanSession = gSystem.mqtt.cleanSession;
  gMqttConfig.autoReconnect = gSystem.mqtt.autoReconnect;
  gMqttConfig.keepAlive = gSystem.mqtt.keepAlive;

  memset(&gModbusConfig, 0, sizeof(gModbusConfig));
  gModbusConfig.baudrate = gSystem.modbus.baudrate;
  gModbusConfig.serialConfig = to_arduino_serial(gSystem.modbus.serialConfig);
  gModbusConfig.txPin = gSystem.modbus.txPin;
  gModbusConfig.rxPin = gSystem.modbus.rxPin;
  gModbusConfig.timeoutMs = gSystem.modbus.timeoutMs;

  gAcqConfig.scanIntervalMs = gSystem.scanIntervalMs;
  gPubConfig.publishIntervalMs = gSystem.publishIntervalMs;

  gPortalConfig.username = gSystem.portalUsername;
  gPortalConfig.password = gSystem.portalPassword;
}

// Reads a whole file into a malloc'd, NUL-terminated buffer.
// *buf = NULL, *len = 0 when the file is missing, empty or too large (the
// parser then reports "missing or empty"; "too large" is reported here).
// Returns SYS_ERR_NO_MEMORY only when the buffer allocation fails.
static sys_status_t read_file(const char* path, size_t maxBytes, char** buf, size_t* len) {
  *buf = NULL;
  *len = 0;
  if (!gStatus.fsMounted) return SYS_OK;

  File file = LittleFS.open(path, "r");
  if (!file) return SYS_OK;

  size_t size = file.size();
  if (size == 0) {
    file.close();
    return SYS_OK;
  }
  if (size > maxBytes) {
    file.close();
    config_status_add_fault(&gStatus, "%s: larger than %lu bytes, ignored", path + 1,
                            (unsigned long)maxBytes);
    return SYS_OK;
  }

  char* data = (char*)malloc(size + 1);
  if (data == NULL) {
    file.close();
    LOG_ERROR(MODULE, "No memory to read %s (%lu bytes)", path, (unsigned long)size);
    return SYS_ERR_NO_MEMORY;
  }
  size_t got = file.readBytes(data, size);
  file.close();
  data[got] = '\0';
  *buf = data;
  *len = got;
  return SYS_OK;
}

static sys_status_t load_system_config(void) {
  char* text = NULL;
  size_t len = 0;
  sys_status_t readStatus = read_file(SYSTEM_CONFIG_PATH, SYSTEM_CONFIG_MAX_BYTES, &text, &len);

  sys_status_t status = config_parse_system(text, len, &gSystem, &gStatus);
  free(text);
  apply_system_config();

  if (gStatus.systemSource == CONFIG_SOURCE_FILE) {
    LOG_INFO(MODULE, "System configuration loaded from %s", SYSTEM_CONFIG_PATH);
  } else {
    LOG_WARN(MODULE, "System configuration: using built-in defaults");
  }
  return readStatus != SYS_OK ? readStatus : status;
}

static sys_status_t load_tags_config(void) {
  char* text = NULL;
  size_t len = 0;
  sys_status_t readStatus = read_file(TAG_CONFIG_PATH, TAG_CONFIG_MAX_BYTES, &text, &len);

  config_tag_list_t list = {NULL, 0};
  sys_status_t status = config_parse_tags(text, len, &list, &gStatus);
  free(text);
  if (readStatus != SYS_OK) status = readStatus;

  sys_status_t regStatus = tag_registry_init(list.count);
  if (regStatus != SYS_OK) {
    config_status_add_fault(&gStatus, "tag registry: no memory, 0 tags");
    config_tag_list_free(&list);
    gStatus.tagsLoaded = 0;
    gStatus.tagsSource = CONFIG_SOURCE_DEFAULTS;
    tag_registry_init(0);
    return regStatus;
  }

  uint16_t added = 0;
  for (uint16_t i = 0; i < list.count; i++) {
    if (tag_registry_add(&list.tags[i]) == SYS_OK) {
      // Ownership of name/unit/topic moved to the registry.
      list.tags[i].name = NULL;
      list.tags[i].unit = NULL;
      list.tags[i].topic = NULL;
      added++;
    } else {
      LOG_ERROR(MODULE, "Failed to insert tag ID %lu", (unsigned long)list.tags[i].tagId);
    }
  }
  config_tag_list_free(&list);
  gStatus.tagsLoaded = added;

  LOG_INFO(MODULE, "Loaded %u tags into registry (%u skipped)", (unsigned)tag_count(),
           (unsigned)gStatus.tagsSkipped);
  return status;
}

sys_status_t config_init(void) {
  if (gConfigLoaded) return gInitResult;

  config_status_reset(&gStatus);
  config_set_fault_hook(log_fault);

  LOG_INFO(MODULE, "Mounting LittleFS filesystem...");
  gStatus.fsMounted = LittleFS.begin(true);
  if (gStatus.fsMounted) {
    LOG_INFO(MODULE, "Mounted LittleFS filesystem successfully");
  } else {
    config_status_add_fault(&gStatus, "LittleFS mount failed, defaults used");
  }

  sys_status_t sysStatus = load_system_config();
  sys_status_t tagStatus = load_tags_config();

  if (config_has_faults(&gStatus)) {
    LOG_WARN(MODULE, "Configuration has %u fault(s)", (unsigned)gStatus.faultTotal);
  }

  gConfigLoaded = true;
  // Only allocation failures are errors; all getters are valid regardless.
  gInitResult = (sysStatus != SYS_OK) ? sysStatus : tagStatus;
  return gInitResult;
}

const config_status_t* config_get_status(void) { return &gStatus; }

const app_wifi_config_t* config_get_wifi(void) { return &gWifiConfig; }
const mqtt_config_t* config_get_mqtt(void) { return &gMqttConfig; }
const modbus_config_t* config_get_modbus(void) { return &gModbusConfig; }
const acquisition_config_t* config_get_acq(void) { return &gAcqConfig; }
const publisher_config_t* config_get_publisher(void) { return &gPubConfig; }
const portal_config_t* config_get_portal(void) { return &gPortalConfig; }
