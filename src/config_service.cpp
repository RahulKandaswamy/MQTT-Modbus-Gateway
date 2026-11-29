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
// 256 KB assumes PSRAM (BOARD_HAS_PSRAM: large malloc()s are served from the
// 8 MB PSRAM). The file buffer plus the parsed JsonDocument need roughly
// 2-3x the file size; internal SRAM alone could not hold that. Lower this
// limit for a board without PSRAM.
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

typedef enum {
  FILE_READ_OK,      // *buf/*len hold the content
  FILE_READ_MISSING, // missing or empty: the parser reports it
  FILE_READ_FAILED   // not usable; `reason` says why (adapter reports it)
} file_read_t;

// Reads a whole file into a malloc'd, NUL-terminated buffer.
static file_read_t read_file(const char* path, size_t maxBytes, char** buf, size_t* len,
                             char* reason, size_t reasonLen) {
  *buf = NULL;
  *len = 0;
  if (!gStatus.fsMounted) {
    snprintf(reason, reasonLen, "no filesystem");
    return FILE_READ_FAILED;
  }

  File file = LittleFS.open(path, "r");
  if (!file) return FILE_READ_MISSING;

  size_t size = file.size();
  switch (config_check_file_size(size, maxBytes)) {
    case CONFIG_FILE_SIZE_EMPTY:
      file.close();
      return FILE_READ_MISSING;
    case CONFIG_FILE_SIZE_TOO_LARGE:
      file.close();
      snprintf(reason, reasonLen, "larger than %lu bytes", (unsigned long)maxBytes);
      return FILE_READ_FAILED;
    case CONFIG_FILE_SIZE_OK:
      break;
  }

  // Buffer size follows the file size: failure is a file fault, not an error.
  char* data = (char*)malloc(size + 1);
  if (data == NULL) {
    file.close();
    snprintf(reason, reasonLen, "not enough memory to read");
    return FILE_READ_FAILED;
  }
  size_t got = file.readBytes(data, size);
  file.close();
  data[got] = '\0';
  *buf = data;
  *len = got;
  return FILE_READ_OK;
}

static void load_system_config(void) {
  char* text = NULL;
  size_t len = 0;
  char reason[40];
  if (read_file(SYSTEM_CONFIG_PATH, SYSTEM_CONFIG_MAX_BYTES, &text, &len, reason,
                sizeof(reason)) == FILE_READ_FAILED) {
    config_system_fallback(&gSystem, &gStatus, reason);
  } else {
    (void)config_parse_system(text, len, &gSystem, &gStatus);  // only fails on NULL args
  }
  free(text);
  apply_system_config();

  if (gStatus.systemSource == CONFIG_SOURCE_FILE) {
    LOG_INFO(MODULE, "System configuration loaded from %s", SYSTEM_CONFIG_PATH);
  } else {
    LOG_WARN(MODULE, "System configuration: using built-in defaults");
  }
}

static void load_tags_config(void) {
  char* text = NULL;
  size_t len = 0;
  char reason[40];
  config_tag_list_t list = {NULL, 0};
  if (read_file(TAG_CONFIG_PATH, TAG_CONFIG_MAX_BYTES, &text, &len, reason,
                sizeof(reason)) == FILE_READ_FAILED) {
    config_tags_fallback(&list, &gStatus, reason);
  } else {
    (void)config_parse_tags(text, len, &list, &gStatus);  // only fails on NULL args
  }
  free(text);

  // Registry size follows the tag count: failure is a file fault (0 tags).
  if (tag_registry_init(list.count) != SYS_OK) {
    config_tags_fallback(&list, &gStatus, "not enough memory for registry");
    (void)tag_registry_init(0);  // capacity 0 allocates nothing, cannot fail
    return;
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
}

sys_status_t config_init(void) {
  if (gConfigLoaded) return SYS_OK;

  config_status_reset(&gStatus);
  config_set_fault_hook(log_fault);

  LOG_INFO(MODULE, "Mounting LittleFS filesystem...");
  gStatus.fsMounted = LittleFS.begin(true);
  if (gStatus.fsMounted) {
    LOG_INFO(MODULE, "Mounted LittleFS filesystem successfully");
  } else {
    config_status_add_file_fault(&gStatus, "LittleFS mount failed");
  }

  load_system_config();
  load_tags_config();

  if (config_has_faults(&gStatus)) {
    LOG_WARN(MODULE, "Configuration has %u fault(s)", (unsigned)gStatus.faultTotal);
    if (gStatus.faultTotal > gStatus.faultCount) {
      LOG_WARN(MODULE, "%u more faults not stored",
               (unsigned)(gStatus.faultTotal - gStatus.faultCount));
    }
  }

  gConfigLoaded = true;
  // Every file-content problem (including memory that grows with the file)
  // is a fault in gStatus, never an error: boot must continue to the portal.
  return SYS_OK;
}

const config_status_t* config_get_status(void) { return &gStatus; }

const app_wifi_config_t* config_get_wifi(void) { return &gWifiConfig; }
const mqtt_config_t* config_get_mqtt(void) { return &gMqttConfig; }
const modbus_config_t* config_get_modbus(void) { return &gModbusConfig; }
const acquisition_config_t* config_get_acq(void) { return &gAcqConfig; }
const publisher_config_t* config_get_publisher(void) { return &gPubConfig; }
const portal_config_t* config_get_portal(void) { return &gPortalConfig; }
