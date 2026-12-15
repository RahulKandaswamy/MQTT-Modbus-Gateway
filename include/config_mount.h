#ifndef CONFIG_MOUNT_H
#define CONFIG_MOUNT_H

/**
 * @file config_mount.h
 * @brief Host-testable mount policy for the configuration filesystem
 *        (ISS-029): never format silently, and never format a partition
 *        that is not corrupt.
 *
 * No Arduino / LittleFS / FreeRTOS dependencies: the filesystem is reached
 * through a config_mount_ops_t table. config_service.cpp provides the
 * LittleFS-backed table; host tests provide counting fakes.
 *
 * Policy (config_mount_fs):
 *   1. mount(); OK: mounted, nothing else.
 *   2. delay_ms(CONFIG_MOUNT_RETRY_DELAY_MS), then mount() once more (a single
 *      transient failure must not cost the data). OK: mounted, no fault.
 *   3. The retry's result decides:
 *      OTHER (no memory, partition missing, ...: the data may be fine):
 *        not mounted, nothing erased, fault "LittleFS mount failed (<err>)".
 *      CORRUPT (the partition holds no valid filesystem):
 *        a. blank = is_blank() (all 0xFF: factory-new board, or firmware
 *           flashed without a filesystem image);
 *        b. format(); fails: not mounted, faults "LittleFS mount failed" and
 *           "LittleFS format failed";
 *        c. mount(); OK: mounted, fault CONFIG_MOUNT_FAULT_FORMATTED_BLANK
 *           (blank, fsFormatted false: nothing was lost) or
 *           CONFIG_MOUNT_FAULT_FORMATTED (fsFormatted true: config lost);
 *           fails: not mounted, faults "LittleFS mount failed[ (<err>)]" and
 *           "LittleFS formatted, mount still failed", fsFormatted = !blank
 *           (the format erased the data anyway).
 *   format() and is_blank() are never called unless both mounts failed and
 *   the second one reported CORRUPT. All faults are file-level.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "config_parse.h"

/* Fault texts (file-level: they start with "LittleFS"). */
#define CONFIG_MOUNT_FAULT_FORMATTED "LittleFS unreadable, formatted (config lost)"
#define CONFIG_MOUNT_FAULT_FORMATTED_BLANK "LittleFS empty, formatted (first boot)"
#define CONFIG_MOUNT_FAULT_MOUNT "LittleFS mount failed"
#define CONFIG_MOUNT_FAULT_FORMAT "LittleFS format failed"
#define CONFIG_MOUNT_FAULT_MOUNT_AFTER_FORMAT "LittleFS formatted, mount still failed"
/* config_mount_fs_no_format: corrupt, left as it is (defaults boot, ADR 0022). */
#define CONFIG_MOUNT_FAULT_NOT_FORMATTED "LittleFS unreadable, not formatted"

/* Pause before the second mount attempt. */
#define CONFIG_MOUNT_RETRY_DELAY_MS 100u

/* Room for the error name of an OTHER mount failure (incl. NUL). Longer
 * names are truncated; the fault stays below CONFIG_FAULT_MSG_LEN. */
#define CONFIG_MOUNT_ERR_NAME_LEN 32

typedef enum {
  CONFIG_MOUNT_IO_OK = 0,       /* mounted */
  CONFIG_MOUNT_IO_CORRUPT = 1,  /* no valid filesystem on the partition: format may fix it */
  CONFIG_MOUNT_IO_OTHER = 2     /* any other failure: formatting would not help or
                                   would erase good data */
} config_mount_io_t;

typedef struct {
  /* Mounts the filesystem without formatting it. For OTHER, may write a
   * short error name (e.g. "ESP_ERR_NO_MEM") into errName (errNameLen
   * bytes, NUL-terminated); left empty otherwise. */
  config_mount_io_t (*mount)(char* errName, size_t errNameLen);
  /* Formats the (unmounted) partition. true on success. */
  bool (*format)(void);
  /* true if the partition start is erased flash (all 0xFF); false if not or
   * if it cannot be read. Called only before format(). */
  bool (*is_blank)(void);
  /* Waits ms milliseconds. */
  void (*delay_ms)(uint32_t ms);
} config_mount_ops_t;

typedef enum {
  CONFIG_MOUNT_OK = 0,                  /* first mount succeeded */
  CONFIG_MOUNT_OK_RETRIED = 1,          /* second mount succeeded; no fault */
  CONFIG_MOUNT_FORMATTED = 2,           /* corrupt, formatted, mounted; config lost */
  CONFIG_MOUNT_FORMATTED_BLANK = 3,     /* blank, formatted, mounted; nothing lost */
  CONFIG_MOUNT_FORMAT_FAILED = 4,       /* corrupt, format failed; not mounted */
  CONFIG_MOUNT_FAILED_AFTER_FORMAT = 5, /* formatted, mount still failed; not mounted */
  CONFIG_MOUNT_FAILED = 6               /* OTHER failure (nothing erased), or bad
                                           arguments; not mounted */
} config_mount_result_t;

/* Bytes from the partition start that is_blank() checks: LittleFS keeps its
 * two superblocks in the first two 4 KB blocks. */
#define CONFIG_MOUNT_BLANK_CHECK_BYTES 8192u

/* true if every byte of buf is 0xFF (erased flash); false for len 0 or
 * buf NULL. Helper for is_blank() implementations that read in chunks. */
bool config_mount_all_erased(const uint8_t* buf, size_t len);

/* Runs the policy above. Sets status->fsMounted and status->fsFormatted and
 * records the faults listed above (through config_status_add_file_fault, so
 * the fault hook sees them); does not reset *status or touch other fields.
 * ops NULL or with a NULL function: nothing is called, CONFIG_MOUNT_FAILED,
 * fsMounted false and "LittleFS mount failed" recorded (if status is set).
 * status NULL: nothing is called, CONFIG_MOUNT_FAILED. */
config_mount_result_t config_mount_fs(const config_mount_ops_t* ops, config_status_t* status);

/* Defaults boot (ADR 0022, ISS-042): a crash loop must never cost the user's
 * files, so this policy never formats. Steps 1-2 as above; if the retry
 * fails, the partition is left untouched and unmounted with one fault:
 * CORRUPT -> CONFIG_MOUNT_FAULT_NOT_FORMATTED, OTHER -> "LittleFS mount
 * failed[ (<err>)]". Returns CONFIG_MOUNT_OK, CONFIG_MOUNT_OK_RETRIED or
 * CONFIG_MOUNT_FAILED; format() and is_blank() are never called (they may be
 * NULL). Sets status->fsMounted, never fsFormatted. ops NULL or mount /
 * delay_ms NULL: nothing called, "LittleFS mount failed", CONFIG_MOUNT_FAILED. */
config_mount_result_t config_mount_fs_no_format(const config_mount_ops_t* ops,
                                                config_status_t* status);

#endif
