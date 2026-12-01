#ifndef CONFIG_MOUNT_H
#define CONFIG_MOUNT_H

/**
 * @file config_mount.h
 * @brief Host-testable mount policy for the configuration filesystem
 *        (ISS-029): never format silently.
 *
 * No Arduino / LittleFS / FreeRTOS dependencies: the filesystem is reached
 * through a config_mount_ops_t table. config_service.cpp provides the
 * LittleFS-backed table; host tests provide counting fakes.
 *
 * Policy (config_mount_fs):
 *   1. mount(); on success: mounted, nothing else.
 *   2. mount() once more (a single transient failure must not cost the data).
 *   3. format(); if it fails: not mounted, file-level faults
 *      "LittleFS mount failed" and "LittleFS format failed"; no further mount.
 *   4. mount() after the format; on success: mounted, fsFormatted, file-level
 *      fault CONFIG_MOUNT_FAULT_FORMATTED. On failure: not mounted,
 *      fsFormatted (the format erased the data anyway), file-level fault
 *      "LittleFS mount failed".
 *   format() is never called while one of the first two mounts succeeds.
 */

#include <stdbool.h>

#include "config_parse.h"

/* Fault texts (file-level: they start with "LittleFS"). */
#define CONFIG_MOUNT_FAULT_FORMATTED "LittleFS unreadable, formatted (config lost)"
#define CONFIG_MOUNT_FAULT_MOUNT "LittleFS mount failed"
#define CONFIG_MOUNT_FAULT_FORMAT "LittleFS format failed"

typedef struct {
  /* Mounts the filesystem without formatting it. true if mounted. */
  bool (*mount)(void);
  /* Formats the (unmounted) partition. true on success. */
  bool (*format)(void);
} config_mount_ops_t;

typedef enum {
  CONFIG_MOUNT_OK = 0,             /* first mount succeeded */
  CONFIG_MOUNT_OK_RETRIED = 1,     /* first mount failed, second succeeded; no fault */
  CONFIG_MOUNT_FORMATTED = 2,      /* both failed, formatted, mounted; data lost */
  CONFIG_MOUNT_FORMAT_FAILED = 3,  /* both failed, format failed; not mounted */
  CONFIG_MOUNT_FAILED = 4          /* formatted but the mount after it failed, or
                                      ops/status invalid; not mounted */
} config_mount_result_t;

/* Runs the policy above. Sets status->fsMounted and status->fsFormatted and
 * records the faults listed above (through config_status_add_file_fault, so
 * the fault hook sees them); does not reset *status or touch other fields.
 * ops NULL or with a NULL function: nothing is called, CONFIG_MOUNT_FAILED,
 * fsMounted false and "LittleFS mount failed" recorded (if status is set).
 * status NULL: nothing is called, CONFIG_MOUNT_FAILED. */
config_mount_result_t config_mount_fs(const config_mount_ops_t* ops, config_status_t* status);

#endif
