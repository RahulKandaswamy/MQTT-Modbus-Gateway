// Host-testable mount policy for the configuration filesystem (ISS-029).
// No Arduino / LittleFS / FreeRTOS includes here (see config_mount.h).

#include "config_mount.h"

#include <stddef.h>

config_mount_result_t config_mount_fs(const config_mount_ops_t* ops, config_status_t* status) {
  if (status == NULL) return CONFIG_MOUNT_FAILED;
  status->fsMounted = false;
  if (ops == NULL || ops->mount == NULL || ops->format == NULL) {
    config_status_add_file_fault(status, "%s", CONFIG_MOUNT_FAULT_MOUNT);
    return CONFIG_MOUNT_FAILED;
  }

  if (ops->mount()) {
    status->fsMounted = true;
    return CONFIG_MOUNT_OK;
  }
  // One retry: a single transient failure must not cost the configuration.
  if (ops->mount()) {
    status->fsMounted = true;
    return CONFIG_MOUNT_OK_RETRIED;
  }

  if (!ops->format()) {
    config_status_add_file_fault(status, "%s", CONFIG_MOUNT_FAULT_MOUNT);
    config_status_add_file_fault(status, "%s", CONFIG_MOUNT_FAULT_FORMAT);
    return CONFIG_MOUNT_FORMAT_FAILED;
  }
  // The format erased every file, whether or not the mount below works.
  status->fsFormatted = true;

  if (!ops->mount()) {
    config_status_add_file_fault(status, "%s", CONFIG_MOUNT_FAULT_MOUNT);
    return CONFIG_MOUNT_FAILED;
  }
  status->fsMounted = true;
  config_status_add_file_fault(status, "%s", CONFIG_MOUNT_FAULT_FORMATTED);
  return CONFIG_MOUNT_FORMATTED;
}
