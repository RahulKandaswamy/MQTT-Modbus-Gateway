#include "config_service.h"
#include <LittleFS.h>
#include <freertos/FreeRTOS.h>
#include <stdlib.h>
#include <string.h>
#include "config_parse.h"
#include "config_store.h"
#include "tag_registry.h"
#include "logger.h"

#define MODULE "CONFIG"

// Paths and size limits (16 KB system, 256 KB tags; the latter assumes PSRAM)
// are defined in config_store.h and apply to loading and saving.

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

// Serializes saves and tag uploads (config_store is not reentrant and
// toggles the global fault hook). A flag, not a FreeRTOS mutex: a tag upload
// holds it across several calls (begin ... commit/discard), and nobody ever
// waits for it (SYS_ERR_BUSY instead).
static portMUX_TYPE gSaveMux = portMUX_INITIALIZER_UNLOCKED;
static bool gSaveBusy = false;

// Tag upload in progress (owned by one task from begin to commit/discard).
static config_tags_upload_t gUpload;
static File gUploadFile;

static bool save_try_lock(void) {
  bool ok;
  portENTER_CRITICAL(&gSaveMux);
  ok = !gSaveBusy;
  if (ok) gSaveBusy = true;
  portEXIT_CRITICAL(&gSaveMux);
  return ok;
}

static void save_unlock(void) {
  portENTER_CRITICAL(&gSaveMux);
  gSaveBusy = false;
  portEXIT_CRITICAL(&gSaveMux);
}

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

/* ------------------------------------------------ LittleFS ops for config_store */

// exists() is checked first everywhere: LittleFS.open(path, "r") and
// LittleFS.remove() log an error for a missing file.
static bool fs_exists(const char* path) {
  return gStatus.fsMounted && LittleFS.exists(path);
}

static bool fs_remove(const char* path) {
  if (!gStatus.fsMounted) return false;
  if (!LittleFS.exists(path)) return true;
  return LittleFS.remove(path);
}

static bool fs_rename(const char* from, const char* to) {
  return gStatus.fsMounted && LittleFS.rename(from, to);
}

static bool fs_write_all(const char* path, const char* data, size_t len) {
  if (!gStatus.fsMounted) return false;
  File file = LittleFS.open(path, "w");
  if (!file) return false;
  size_t written = file.write((const uint8_t*)data, len);
  file.close();  // close() reports no error; config_store reads the file back
  return written == len;
}

// Reads a whole file into a malloc'd, NUL-terminated buffer.
static config_read_t fs_read_all(const char* path, size_t maxBytes, char** buf, size_t* len,
                                 char* reason, size_t reasonLen) {
  *buf = NULL;
  *len = 0;
  if (!gStatus.fsMounted) {
    snprintf(reason, reasonLen, "no filesystem");
    return CONFIG_READ_FAILED;
  }
  if (!LittleFS.exists(path)) return CONFIG_READ_MISSING;

  File file = LittleFS.open(path, "r");
  if (!file) {
    snprintf(reason, reasonLen, "cannot open");
    return CONFIG_READ_FAILED;
  }

  size_t size = file.size();
  switch (config_check_file_size(size, maxBytes)) {
    case CONFIG_FILE_SIZE_EMPTY:
      file.close();
      return CONFIG_READ_MISSING;
    case CONFIG_FILE_SIZE_TOO_LARGE:
      file.close();
      snprintf(reason, reasonLen, "larger than %lu bytes", (unsigned long)maxBytes);
      return CONFIG_READ_TOO_LARGE;
    case CONFIG_FILE_SIZE_OK:
      break;
  }

  // Buffer size follows the file size: failure is a file fault, not an error.
  char* data = (char*)malloc(size + 1);
  if (data == NULL) {
    file.close();
    snprintf(reason, reasonLen, "not enough memory to read");
    return CONFIG_READ_NO_MEMORY;
  }
  size_t got = file.readBytes(data, size);
  file.close();
  if (got != size) {
    free(data);
    snprintf(reason, reasonLen, "read error");
    return CONFIG_READ_FAILED;
  }
  data[got] = '\0';
  *buf = data;
  *len = got;
  return CONFIG_READ_OK;
}

static const config_fs_ops_t kFsOps = {fs_exists, fs_remove, fs_rename, fs_write_all,
                                       fs_read_all};

/* ------------------------------------------------------------------- loading */

static void load_system_config(void) {
  if (gStatus.fsMounted) {
    config_store_load_system(&kFsOps, &gSystem, &gStatus);
  } else {
    config_system_fallback(&gSystem, &gStatus, "no filesystem");
  }
  apply_system_config();

  if (gStatus.systemSource == CONFIG_SOURCE_DEFAULTS) {
    LOG_WARN(MODULE, "System configuration: using built-in defaults");
  } else if (gStatus.systemFromBackup) {
    LOG_WARN(MODULE, "System configuration loaded from backup %s", CONFIG_SYSTEM_BAK_PATH);
  } else {
    LOG_INFO(MODULE, "System configuration loaded from %s", CONFIG_SYSTEM_PATH);
  }
}

static void load_tags_config(void) {
  config_tag_list_t list = {NULL, 0};
  if (gStatus.fsMounted) {
    config_store_load_tags(&kFsOps, &list, &gStatus);
  } else {
    config_tags_fallback(&list, &gStatus, "no filesystem");
  }
  if (gStatus.tagsFromBackup) {
    LOG_WARN(MODULE, "Tag configuration loaded from backup %s", CONFIG_TAGS_BAK_PATH);
  }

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

/* -------------------------------------------------------------------- saving */

// Takes the save lock without waiting (callers run on the httpd task).
// Records why a save could not start (the fault hook logs it once).
static sys_status_t save_begin(const char* file, config_status_t* result) {
  config_status_reset(result);
  if (!gConfigLoaded) {
    config_status_add_file_fault(result, "%s: save failed, config not initialised", file);
    return SYS_ERR_INVALID_STATE;
  }
  if (!save_try_lock()) {
    config_status_add_file_fault(result, "%s: save failed, another save running", file);
    return SYS_ERR_BUSY;
  }
  return SYS_OK;
}

// Logs the outcome once: OK at INFO, rejects/failures with each stored reason.
static void log_save_result(const char* file, sys_status_t rc, const config_status_t* r) {
  if (rc == SYS_OK) {
    LOG_INFO(MODULE, "Saved %s (previous file kept as .bak)", file);
    return;
  }
  if (rc == SYS_ERR_INVALID_PARAM) {
    LOG_WARN(MODULE, "Rejected %s: %u fault(s), nothing changed", file, (unsigned)r->faultTotal);
  } else {
    LOG_ERROR(MODULE, "Saving %s failed (status %d)", file, (int)rc);
  }
  uint8_t n = r->faultCount > CONFIG_MAX_FAULTS ? CONFIG_MAX_FAULTS : r->faultCount;
  for (uint8_t i = 0; i < n; i++) LOG_WARN(MODULE, "  %s", r->faults[i]);
}

sys_status_t config_save_system(const char* text, size_t len, config_status_t* result) {
  if (result == NULL) return SYS_ERR_INVALID_PARAM;
  sys_status_t rc = save_begin("system_config.json", result);
  if (rc != SYS_OK) return rc;
  rc = config_store_save_system(&kFsOps, text, len, result);
  save_unlock();
  log_save_result("system_config.json", rc, result);
  return rc;
}

sys_status_t config_begin_tags_upload(void) {
  if (!gConfigLoaded) return SYS_ERR_INVALID_STATE;
  if (!gStatus.fsMounted) {
    LOG_ERROR(MODULE, "Tag upload refused: no filesystem");
    return SYS_ERR_FAIL;
  }
  if (!save_try_lock()) return SYS_ERR_BUSY;  // a save or another upload is running

  config_store_discard_tags(&kFsOps);  // stale .tmp from an earlier attempt
  gUploadFile = LittleFS.open(CONFIG_TAGS_TMP_PATH, "w");
  if (!gUploadFile) {
    save_unlock();
    LOG_ERROR(MODULE, "Tag upload: cannot create %s", CONFIG_TAGS_TMP_PATH);
    return SYS_ERR_FAIL;
  }
  config_tags_upload_start(&gUpload);
  LOG_INFO(MODULE, "Tag upload started");
  return SYS_OK;
}

sys_status_t config_tags_upload_write(const uint8_t* data, size_t len) {
  if (data == NULL && len > 0) return SYS_ERR_INVALID_PARAM;
  sys_status_t rc = config_tags_upload_accept(&gUpload, len);
  if (rc != SYS_OK || len == 0) return rc;
  size_t written = gUploadFile.write(data, len);
  config_tags_upload_wrote(&gUpload, len, written);
  return written == len ? SYS_OK : SYS_ERR_FAIL;
}

sys_status_t config_commit_tags_upload(config_status_t* result) {
  if (result == NULL) return SYS_ERR_INVALID_PARAM;
  if (!gUpload.active) {
    // Not ours to release: the lock is not held for us.
    (void)config_tags_upload_finish(&gUpload, result);  // records "no upload started"
    return SYS_ERR_INVALID_STATE;
  }
  gUploadFile.close();
  sys_status_t rc = config_tags_upload_finish(&gUpload, result);
  if (rc == SYS_OK) {
    rc = config_store_commit_tags(&kFsOps, result);
  } else {
    config_store_discard_tags(&kFsOps);
  }
  save_unlock();
  log_save_result("tag_config.json", rc, result);
  return rc;
}

sys_status_t config_discard_tags_upload(void) {
  if (config_tags_upload_abort(&gUpload) != SYS_OK) return SYS_ERR_INVALID_STATE;
  gUploadFile.close();
  config_store_discard_tags(&kFsOps);
  save_unlock();
  LOG_INFO(MODULE, "Tag upload discarded");
  return SYS_OK;
}

const app_wifi_config_t* config_get_wifi(void) { return &gWifiConfig; }
const mqtt_config_t* config_get_mqtt(void) { return &gMqttConfig; }
const modbus_config_t* config_get_modbus(void) { return &gModbusConfig; }
const acquisition_config_t* config_get_acq(void) { return &gAcqConfig; }
const publisher_config_t* config_get_publisher(void) { return &gPubConfig; }
const portal_config_t* config_get_portal(void) { return &gPortalConfig; }
