#ifndef TAG_RUNTIME_H
#define TAG_RUNTIME_H

#include "tag_registry.h"
#include "system_err.h"

// Renamed from tag_data_t to tag_runtime_t
typedef struct {
  const tag_config_t* config;
  tag_value_t value;         
  uint32_t timestamp;
  bool valid;
  bool changed;
} tag_runtime_t;

/* tag_runtime_lock() waits at most this long for the mutex (ISS-005). Users
 * hold it for microseconds (copy a value in or out), so a timeout means the
 * holder hangs: the waiter gives up and keeps beating its own watchdog, and
 * the hung holder is the task its watchdog names. */
#define TAG_RUNTIME_LOCK_TIMEOUT_MS 1000u
/* Lock timeouts are logged (ERROR) at most once per this interval, with the
 * number left out since the previous line. */
#define TAG_RUNTIME_LOCK_LOG_INTERVAL_MS 10000u

sys_status_t tag_runtime_init();

/* Take the runtime mutex; any task, not from an ISR or a critical section.
 * SYS_OK: held, call tag_runtime_unlock() after copying (no logging, no
 *   blocking while holding it, firmware-conventions §4).
 * SYS_ERR_TIMEOUT: not taken within TAG_RUNTIME_LOCK_TIMEOUT_MS (logged,
 *   rate-limited). Do not touch runtime values and do not unlock; skip the
 *   item (a reader) or drop the update (a writer).
 * SYS_ERR_INVALID_STATE: not initialised. */
sys_status_t tag_runtime_lock(void);

/* Release the mutex taken by tag_runtime_lock() in the calling task.
 * SYS_ERR_INVALID_STATE (nothing released): not initialised, or the caller
 * does not hold the mutex (e.g. after a failed lock). */
sys_status_t tag_runtime_unlock(void);

tag_runtime_t* tag_runtime_get(uint32_t tagId);
tag_runtime_t* tag_runtime_get_at(uint16_t idx);
/* Index (for tag_runtime_get_at, = registry index) of the tag with this
 * tagId. False if not initialised, not found, or index is NULL. No logging,
 * no lock (configs are set at init and never change). */
bool tag_runtime_index_of(uint32_t tagId, uint16_t* index);
void tag_runtime_print(const tag_runtime_t* tag);

#endif