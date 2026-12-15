// Host-testable mount policy for the configuration filesystem (ISS-029).
// No Arduino / LittleFS / FreeRTOS includes here (see config_mount.h).

#include "config_mount.h"

#include <stddef.h>
#include <string.h>

bool config_mount_all_erased(const uint8_t* buf, size_t len) {
  if (buf == NULL || len == 0) return false;
  for (size_t i = 0; i < len; i++) {
    if (buf[i] != 0xFF) return false;
  }
  return true;
}

// One mount attempt; errName receives the error name of an OTHER failure
// (always NUL-terminated, empty if the op wrote none).
static config_mount_io_t try_mount(const config_mount_ops_t* ops, char* errName) {
  errName[0] = '\0';
  config_mount_io_t r = ops->mount(errName, CONFIG_MOUNT_ERR_NAME_LEN);
  errName[CONFIG_MOUNT_ERR_NAME_LEN - 1] = '\0';
  if (r != CONFIG_MOUNT_IO_OK && r != CONFIG_MOUNT_IO_CORRUPT) r = CONFIG_MOUNT_IO_OTHER;
  if (r != CONFIG_MOUNT_IO_OTHER) errName[0] = '\0';
  return r;
}

// "LittleFS mount failed", plus " (<err>)" when the op named the error.
static void add_mount_fault(config_status_t* status, const char* errName) {
  if (errName[0] != '\0') {
    config_status_add_file_fault(status, "%s (%s)", CONFIG_MOUNT_FAULT_MOUNT, errName);
  } else {
    config_status_add_file_fault(status, "%s", CONFIG_MOUNT_FAULT_MOUNT);
  }
}

// Mount and the one retry, shared by both policies. *last: the retry's
// result (only meaningful when the return is CONFIG_MOUNT_FAILED).
static config_mount_result_t mount_with_retry(const config_mount_ops_t* ops,
                                              config_status_t* status, char* errName,
                                              config_mount_io_t* last) {
  *last = CONFIG_MOUNT_IO_OTHER;
  if (try_mount(ops, errName) == CONFIG_MOUNT_IO_OK) {
    status->fsMounted = true;
    return CONFIG_MOUNT_OK;
  }

  // One retry after a pause: a single transient failure must not cost the
  // configuration.
  ops->delay_ms(CONFIG_MOUNT_RETRY_DELAY_MS);
  *last = try_mount(ops, errName);
  if (*last == CONFIG_MOUNT_IO_OK) {
    status->fsMounted = true;
    return CONFIG_MOUNT_OK_RETRIED;
  }
  return CONFIG_MOUNT_FAILED;
}

config_mount_result_t config_mount_fs_no_format(const config_mount_ops_t* ops,
                                                config_status_t* status) {
  if (status == NULL) return CONFIG_MOUNT_FAILED;
  status->fsMounted = false;
  if (ops == NULL || ops->mount == NULL || ops->delay_ms == NULL) {
    config_status_add_file_fault(status, "%s", CONFIG_MOUNT_FAULT_MOUNT);
    return CONFIG_MOUNT_FAILED;
  }
  char errName[CONFIG_MOUNT_ERR_NAME_LEN];
  config_mount_io_t r;
  config_mount_result_t res = mount_with_retry(ops, status, errName, &r);
  if (res != CONFIG_MOUNT_FAILED) return res;
  if (r == CONFIG_MOUNT_IO_CORRUPT) {
    config_status_add_file_fault(status, "%s", CONFIG_MOUNT_FAULT_NOT_FORMATTED);
  } else {
    add_mount_fault(status, errName);
  }
  return CONFIG_MOUNT_FAILED;
}

config_mount_result_t config_mount_fs(const config_mount_ops_t* ops, config_status_t* status) {
  if (status == NULL) return CONFIG_MOUNT_FAILED;
  status->fsMounted = false;
  if (ops == NULL || ops->mount == NULL || ops->format == NULL || ops->is_blank == NULL ||
      ops->delay_ms == NULL) {
    config_status_add_file_fault(status, "%s", CONFIG_MOUNT_FAULT_MOUNT);
    return CONFIG_MOUNT_FAILED;
  }

  char errName[CONFIG_MOUNT_ERR_NAME_LEN];
  config_mount_io_t r;
  config_mount_result_t res = mount_with_retry(ops, status, errName, &r);
  if (res != CONFIG_MOUNT_FAILED) return res;
  if (r != CONFIG_MOUNT_IO_CORRUPT) {
    // Not a broken filesystem (no memory, no partition, ...): formatting
    // would not help and could erase good data.
    add_mount_fault(status, errName);
    return CONFIG_MOUNT_FAILED;
  }

  // Corrupt. Erased flash (first boot) loses nothing; anything else does.
  bool blank = ops->is_blank();
  if (!ops->format()) {
    config_status_add_file_fault(status, "%s", CONFIG_MOUNT_FAULT_MOUNT);
    config_status_add_file_fault(status, "%s", CONFIG_MOUNT_FAULT_FORMAT);
    return CONFIG_MOUNT_FORMAT_FAILED;
  }
  // The format erased every file, whether or not the mount below works.
  status->fsFormatted = !blank;

  if (try_mount(ops, errName) != CONFIG_MOUNT_IO_OK) {
    add_mount_fault(status, errName);
    config_status_add_file_fault(status, "%s", CONFIG_MOUNT_FAULT_MOUNT_AFTER_FORMAT);
    return CONFIG_MOUNT_FAILED_AFTER_FORMAT;
  }
  status->fsMounted = true;
  if (blank) {
    config_status_add_file_fault(status, "%s", CONFIG_MOUNT_FAULT_FORMATTED_BLANK);
    return CONFIG_MOUNT_FORMATTED_BLANK;
  }
  config_status_add_file_fault(status, "%s", CONFIG_MOUNT_FAULT_FORMATTED);
  return CONFIG_MOUNT_FORMATTED;
}
