#include "config_service.h"
#include <LittleFS.h>
#include <esp_err.h>
#include <esp_littlefs.h>
#include <esp_partition.h>
#include <freertos/FreeRTOS.h>
#include <stdlib.h>
#include <string.h>
#include "config_mount.h"
#include "config_parse.h"
#include "config_store.h"
#include "system_fault_inject.h"
#include "system_health.h"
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
// The decisions (who holds it, upload ids, stale uploads) are host-tested in
// config_store (config_lock_*); every call runs inside gSaveMux, file work
// runs outside it.
static portMUX_TYPE gSaveMux = portMUX_INITIALIZER_UNLOCKED;
static config_save_lock_t gLock;

// File of the current tag upload. Touched only by the upload owner while it
// is inside a call (inCall), or by whoever reclaimed the lock from an
// abandoned upload (the old id no longer works).
static File gUploadFile;


static void log_fault(const char* msg) { LOG_WARN(MODULE, "%s", msg); }

static uint32_t to_arduino_serial(config_serial_mode_t mode) {
  switch (mode) {
    case CONFIG_SERIAL_8E1: return SERIAL_8E1;
    case CONFIG_SERIAL_8O1: return SERIAL_8O1;
    case CONFIG_SERIAL_8N2: return SERIAL_8N2;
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
  gAcqConfig.modbusTimeoutMs = gSystem.modbus.timeoutMs; // value age limit (ISS-043)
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

/* --------------------------------------------- LittleFS ops for config_mount */

// Same values as LittleFS.begin()'s defaults (partition "spiffs" in
// default_16MB.csv, mounted at /littlefs).
#define LFS_BASE_PATH "/littlefs"
#define LFS_PARTITION_LABEL "spiffs"
#define LFS_MAX_OPEN_FILES 10

static void set_err_name(char* errName, size_t errNameLen, const char* what, esp_err_t err) {
  snprintf(errName, errNameLen, "%s%s", what, esp_err_to_name(err));
}

// LittleFS.begin() returns a bool for every error, but only ESP_FAIL (lfs
// could not mount what is on the partition) may be fixed by formatting.
// Note: esp_littlefs 1.14.1 also reports every other lfs_mount error as
// ESP_FAIL (flash I/O error, lfs cache allocation, on-disk version mismatch),
// so those count as corrupt too (ISS-029 known limit; two attempts needed);
// ESP_ERR_NO_MEM, ESP_ERR_NOT_FOUND (no partition), ESP_ERR_INVALID_STATE
// (already mounted / encrypted) must never lead to a format. So the mount is
// probed with esp_vfs_littlefs_register() directly (format_if_mount_failed =
// false, the same conf begin() builds), unregistered again, and then mounted
// through LittleFS.begin(false) so the Arduino wrapper sets its mountpoint
// (begin() returns early, without setting it, if the partition is already
// mounted).
static config_mount_io_t lfs_mount(char* errName, size_t errNameLen) {
  if (esp_littlefs_mounted(LFS_PARTITION_LABEL)) {
    // Left mounted by someone else: unmount so begin() mounts it itself.
    esp_err_t err = esp_vfs_littlefs_unregister(LFS_PARTITION_LABEL);
    if (err != ESP_OK) {
      set_err_name(errName, errNameLen, "unmount ", err);
      return CONFIG_MOUNT_IO_OTHER;
    }
  }

  esp_vfs_littlefs_conf_t conf;
  memset(&conf, 0, sizeof(conf));
  conf.base_path = LFS_BASE_PATH;
  conf.partition_label = LFS_PARTITION_LABEL;
  conf.partition = NULL;
  conf.format_if_mount_failed = false;
  conf.read_only = false;
  conf.dont_mount = false;
  conf.grow_on_mount = true;

  esp_err_t err = esp_vfs_littlefs_register(&conf);
  if (err == ESP_FAIL) return CONFIG_MOUNT_IO_CORRUPT;
  if (err != ESP_OK) {
    set_err_name(errName, errNameLen, "", err);
    return CONFIG_MOUNT_IO_OTHER;
  }
  err = esp_vfs_littlefs_unregister(LFS_PARTITION_LABEL);
  if (err != ESP_OK) {
    // Still mounted by the probe; the next attempt unmounts it first.
    set_err_name(errName, errNameLen, "unmount ", err);
    return CONFIG_MOUNT_IO_OTHER;
  }
  if (!LittleFS.begin(false, LFS_BASE_PATH, LFS_MAX_OPEN_FILES, LFS_PARTITION_LABEL)) {
    snprintf(errName, errNameLen, "begin after probe");
    return CONFIG_MOUNT_IO_OTHER;
  }
  return CONFIG_MOUNT_IO_OK;
}

// esp_littlefs_format() with the label, not LittleFS.format(): that one uses
// the label stored by begin(), which is never called when the probe fails.
// The core 0 watchdog is paused as LittleFS.format() does. (esp_littlefs 1.14.1
// only writes a new filesystem into the first blocks, so this is short;
// enableCore0WDT() re-adds IDLE0 to the task watchdog unconditionally: keep in
// mind for ISS-005.)
static bool lfs_format(void) {
  disableCore0WDT();
  esp_err_t err = esp_littlefs_format(LFS_PARTITION_LABEL);
  enableCore0WDT();
  if (err != ESP_OK) {
    LOG_ERROR(MODULE, "LittleFS format failed: %s", esp_err_to_name(err));
    return false;
  }
  return true;
}

// Reads the first CONFIG_MOUNT_BLANK_CHECK_BYTES of the partition in small
// chunks (stack). Unreadable counts as not blank (the "config lost" wording
// is the safe one).
static bool lfs_is_blank(void) {
  const esp_partition_t* part = esp_partition_find_first(
      ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, LFS_PARTITION_LABEL);
  if (part == NULL) return false;
  size_t total = part->size < CONFIG_MOUNT_BLANK_CHECK_BYTES ? part->size
                                                             : CONFIG_MOUNT_BLANK_CHECK_BYTES;
  uint8_t buf[256];
  for (size_t off = 0; off < total; off += sizeof(buf)) {
    size_t n = total - off < sizeof(buf) ? total - off : sizeof(buf);
    if (esp_partition_read(part, off, buf, n) != ESP_OK) return false;
    if (!config_mount_all_erased(buf, n)) return false;
  }
  return total > 0;
}

static void lfs_delay_ms(uint32_t ms) { delay(ms); }

static const config_mount_ops_t kMountOps = {lfs_mount, lfs_format, lfs_is_blank, lfs_delay_ms};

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

// Hands the parsed tags to the registry (ownership of the strings moves) and
// frees the list.
static void register_tags(config_tag_list_t* list) {
  // Registry size follows the tag count: failure is a file fault (0 tags).
  if (tag_registry_init(list->count) != SYS_OK) {
    config_tags_fallback(list, &gStatus, "not enough memory for registry");
    (void)tag_registry_init(0);  // capacity 0 allocates nothing, cannot fail
    return;
  }

  uint16_t added = 0;
  for (uint16_t i = 0; i < list->count; i++) {
    if (tag_registry_add(&list->tags[i]) == SYS_OK) {
      // Ownership of name/unit/topic moved to the registry.
      list->tags[i].name = NULL;
      list->tags[i].unit = NULL;
      list->tags[i].topic = NULL;
      added++;
    } else {
      LOG_ERROR(MODULE, "Failed to insert tag ID %lu", (unsigned long)list->tags[i].tagId);
    }
  }
  config_tag_list_free(list);
  gStatus.tagsLoaded = added;

  LOG_INFO(MODULE, "Loaded %u tags into registry (%u skipped)", (unsigned)tag_count(),
           (unsigned)gStatus.tagsSkipped);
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
  register_tags(&list);
}

// ADR 0022 / ISS-042: built-in defaults and 0 tags; no configuration file
// (main, .bak, .tmp) is opened, read, parsed, renamed or removed.
static void load_defaults_boot(void) {
  config_tag_list_t list = {NULL, 0};
  config_store_load_defaults_boot(&gSystem, &list, &gStatus);
  apply_system_config();
  LOG_WARN(MODULE, "Configuration files not read after repeated crashes: built-in defaults, "
                   "0 tags, Wi-Fi station off (ADR 0022)");
  register_tags(&list);
}

static void load_files(void);

sys_status_t config_init(void) {
  if (gConfigLoaded) return SYS_OK;

  config_status_reset(&gStatus);
  config_set_fault_hook(log_fault);

  // ADR 0022: decided by the "health record" boot step, which runs first.
  const bool defaultsBoot = system_health_defaults_boot();
  // Saves read the current file to judge it, except on a defaults boot
  // (set again by config_store_load_defaults_boot below).
  config_store_set_current_unread(false);

  // Never format silently (ISS-029): retry the mount once, format only a
  // corrupt or blank partition and report it (faults are logged by the hook).
  // A defaults boot never formats: a crash loop must not cost the files. The
  // mount itself reads LittleFS metadata only, no configuration file, and is
  // needed so a portal save can repair the configuration on this boot.
  LOG_INFO(MODULE, "Mounting LittleFS filesystem...");
  config_mount_result_t mounted = defaultsBoot ? config_mount_fs_no_format(&kMountOps, &gStatus)
                                               : config_mount_fs(&kMountOps, &gStatus);
  switch (mounted) {
    case CONFIG_MOUNT_OK:
      LOG_INFO(MODULE, "Mounted LittleFS filesystem successfully");
      break;
    case CONFIG_MOUNT_OK_RETRIED:
      LOG_WARN(MODULE, "Mounted LittleFS filesystem on the second attempt");
      break;
    case CONFIG_MOUNT_FORMATTED:
      LOG_ERROR(MODULE, "LittleFS was corrupt and was formatted: configuration files and "
                        "backups erased");
      break;
    case CONFIG_MOUNT_FORMATTED_BLANK:
      LOG_WARN(MODULE, "LittleFS partition was empty and was formatted (first boot)");
      break;
    case CONFIG_MOUNT_FORMAT_FAILED:
    case CONFIG_MOUNT_FAILED_AFTER_FORMAT:
    case CONFIG_MOUNT_FAILED:
      if (defaultsBoot) {
        LOG_ERROR(MODULE, "No filesystem (not formatted on a defaults boot): saves fail until "
                          "a normal boot");
      } else {
        LOG_ERROR(MODULE, "No filesystem: running on built-in defaults");
      }
      break;
  }

  if (defaultsBoot) {
    // Not even the legacy cleanup: the files stay exactly as they are.
    load_defaults_boot();
  } else {
    load_files();
  }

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

// Normal boot: legacy cleanup, then both files (with .tmp cleanup and .bak
// fallback, config_store).
static void load_files(void) {
  if (gStatus.fsMounted) {
    // Older firmware served the portal from LittleFS; it is built in now
    // (ADR 0006). Not a fault.
    switch (config_store_remove_legacy(&kFsOps)) {
      case CONFIG_LEGACY_REMOVED:
        LOG_INFO(MODULE, "Removed legacy %s (portal is built into the firmware)",
                 CONFIG_LEGACY_PORTAL_PATH);
        break;
      case CONFIG_LEGACY_FAILED:
        LOG_WARN(MODULE, "Could not remove legacy %s", CONFIG_LEGACY_PORTAL_PATH);
        break;
      case CONFIG_LEGACY_NONE:
        break;
    }
  }

  // ISS-042 hardware test (fault build only; constant false otherwise): a
  // configuration that crashes the parser, just before the first read.
  if (gStatus.fsMounted && system_fault_crash_config_armed()) {
    LOG_ERROR(MODULE, "fault crash-config armed: aborting before reading the configuration");
    abort();
  }

  load_system_config();
  load_tags_config();
}

const config_status_t* config_get_status(void) { return &gStatus; }

const config_system_t* config_get_system(void) { return &gSystem; }

/* -------------------------------------------------------------------- saving */

// Read inside the critical section, so every lastActivityMs stored and every
// age computed follow one order (no "now" older than a stored activity).
// millis() reads esp_timer, which may be called with interrupts disabled.
static uint32_t now_ms(void) { return (uint32_t)millis(); }

// Takes the lock for a save or a new upload without waiting; drops an
// abandoned (stale) upload first.
static sys_status_t lock_take(config_lock_owner_t who, uint32_t* uploadId) {
  bool reclaimed = false;
  portENTER_CRITICAL(&gSaveMux);
  sys_status_t rc = config_lock_take(&gLock, who, now_ms(), uploadId, &reclaimed);
  portEXIT_CRITICAL(&gSaveMux);
  if (rc == SYS_OK && reclaimed) {
    // The old owner is not inside a call and its id no longer works.
    gUploadFile.close();
    config_store_discard_tags(&kFsOps);
    LOG_WARN(MODULE, "Abandoned tag upload discarded");
  }
  return rc;
}

static void lock_release(void) {
  portENTER_CRITICAL(&gSaveMux);
  config_lock_release(&gLock);
  portEXIT_CRITICAL(&gSaveMux);
}

static sys_status_t upload_enter(uint32_t uploadId) {
  portENTER_CRITICAL(&gSaveMux);
  sys_status_t rc = config_lock_enter_upload(&gLock, uploadId, now_ms());
  portEXIT_CRITICAL(&gSaveMux);
  return rc;
}

static void upload_leave(uint32_t uploadId, bool endUpload) {
  portENTER_CRITICAL(&gSaveMux);
  config_lock_leave_upload(&gLock, uploadId, now_ms(), endUpload);
  portEXIT_CRITICAL(&gSaveMux);
}

// Takes the lock for a save. Records why a save could not start (the fault
// hook logs it once).
static sys_status_t save_begin(const char* file, config_status_t* result) {
  config_status_reset(result);
  if (!gConfigLoaded) {
    config_status_add_file_fault(result, "%s: save failed, config not initialised", file);
    return SYS_ERR_INVALID_STATE;
  }
  if (lock_take(CONFIG_LOCK_SAVE, NULL) != SYS_OK) {
    config_status_add_file_fault(result, "%s: save failed, another save running", file);
    return SYS_ERR_BUSY;
  }
  return SYS_OK;
}

// Logs the outcome once: OK at INFO, rejects/failures with each stored reason.
// keptCrashed: a defaults-boot save moved the unread file to <file>.crashed.
static void log_save_result(const char* file, sys_status_t rc, const config_status_t* r,
                            bool keptCrashed) {
  if (rc == SYS_OK) {
    if (keptCrashed) {
      LOG_WARN(MODULE, "Saved %s; the file that was in use was not read (defaults boot) and "
                       "was kept as %s.crashed", file, file);
    } else {
      LOG_INFO(MODULE, "Saved %s (previous file kept as .bak)", file);
    }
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
  // Read while the lock is held: the flag belongs to this save.
  bool keptCrashed = rc == SYS_OK && config_store_last_save_kept_crashed();
  lock_release();
  log_save_result("system_config.json", rc, result, keptCrashed);
  return rc;
}

sys_status_t config_begin_tags_upload(uint32_t* uploadId) {
  if (uploadId == NULL) return SYS_ERR_INVALID_PARAM;
  *uploadId = 0;
  if (!gConfigLoaded) return SYS_ERR_INVALID_STATE;
  if (!gStatus.fsMounted) {
    LOG_ERROR(MODULE, "Tag upload refused: no filesystem");
    return SYS_ERR_FAIL;
  }
  uint32_t id = 0;
  if (lock_take(CONFIG_LOCK_UPLOAD, &id) != SYS_OK) return SYS_ERR_BUSY;

  // Inside the begin call (inCall): nobody can reclaim this upload meanwhile.
  config_store_discard_tags(&kFsOps);  // stale .tmp from an earlier attempt
  gUploadFile = LittleFS.open(CONFIG_TAGS_TMP_PATH, "w");
  if (!gUploadFile) {
    upload_leave(id, true);
    LOG_ERROR(MODULE, "Tag upload: cannot create %s", CONFIG_TAGS_TMP_PATH);
    return SYS_ERR_FAIL;
  }
  upload_leave(id, false);
  *uploadId = id;
  LOG_INFO(MODULE, "Tag upload %lu started", (unsigned long)id);
  return SYS_OK;
}

sys_status_t config_tags_upload_write(uint32_t uploadId, const uint8_t* data, size_t len) {
  if (data == NULL && len > 0) return SYS_ERR_INVALID_PARAM;
  sys_status_t rc = upload_enter(uploadId);
  if (rc != SYS_OK) return rc;
  rc = config_tags_upload_accept(&gLock.upload, len);
  if (rc == SYS_OK && len > 0) {
    size_t written = gUploadFile.write(data, len);
    config_tags_upload_wrote(&gLock.upload, len, written);
    if (written != len) rc = SYS_ERR_FAIL;
  }
  upload_leave(uploadId, false);
  return rc;
}

sys_status_t config_commit_tags_upload(uint32_t uploadId, config_status_t* result) {
  if (result == NULL) return SYS_ERR_INVALID_PARAM;
  sys_status_t rc = upload_enter(uploadId);
  if (rc != SYS_OK) {
    config_status_reset(result);
    config_status_add_file_fault(result, "tag_config.json: save failed, upload not active");
    return rc;
  }
  gUploadFile.close();
  rc = config_tags_upload_finish(&gLock.upload, result);
  if (rc == SYS_OK) {
    rc = config_store_commit_tags(&kFsOps, result);
  } else {
    config_store_discard_tags(&kFsOps);
  }
  bool keptCrashed = rc == SYS_OK && config_store_last_save_kept_crashed();
  upload_leave(uploadId, true);
  log_save_result("tag_config.json", rc, result, keptCrashed);
  return rc;
}

sys_status_t config_discard_tags_upload(uint32_t uploadId) {
  sys_status_t rc = upload_enter(uploadId);
  if (rc != SYS_OK) return rc;
  gUploadFile.close();
  config_store_discard_tags(&kFsOps);
  upload_leave(uploadId, true);
  LOG_INFO(MODULE, "Tag upload %lu discarded", (unsigned long)uploadId);
  return SYS_OK;
}

const app_wifi_config_t* config_get_wifi(void) { return &gWifiConfig; }
const mqtt_config_t* config_get_mqtt(void) { return &gMqttConfig; }
const modbus_config_t* config_get_modbus(void) { return &gModbusConfig; }
const acquisition_config_t* config_get_acq(void) { return &gAcqConfig; }
const publisher_config_t* config_get_publisher(void) { return &gPubConfig; }
const portal_config_t* config_get_portal(void) { return &gPortalConfig; }
