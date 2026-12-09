#include "acquisition_result.h"

#include <stddef.h>

bool acquisition_read_fail_invalidates(sys_status_t status, bool temporary) {
  if (status == SYS_OK) return false;  // not a failure
  return !temporary;
}

bool acquisition_not_sent_invalidates(sys_status_t postStatus) {
  if (postStatus == SYS_OK) return false;        // posted: not a failure
  if (postStatus == SYS_ERR_BUSY) return false;  // dispatcher queue full: keep
  return true;
}

/* A failure that invalidates (or not) a tag: the common tail of both apply
 * functions. */
static acquisition_apply_t apply_failure(tag_runtime_t* rt, bool invalidate) {
  if (!rt->valid) return ACQ_APPLY_NONE;  // stays invalid either way
  if (!invalidate) return ACQ_APPLY_KEPT;
  rt->valid = false;
  return ACQ_APPLY_INVALIDATED;
}

acquisition_apply_t acquisition_apply_response(tag_runtime_t* rt, sys_status_t status,
                                               bool temporary, const tag_value_t* value,
                                               uint32_t nowMs) {
  if (rt == NULL) return ACQ_APPLY_NONE;
  if (status == SYS_OK) {
    if (value == NULL) return ACQ_APPLY_NONE;
    rt->value = *value;
    rt->valid = true;
    rt->timestamp = nowMs;
    rt->changed = true;
    return ACQ_APPLY_STORED;
  }
  return apply_failure(rt, acquisition_read_fail_invalidates(status, temporary));
}

acquisition_apply_t acquisition_apply_not_sent(tag_runtime_t* rt, sys_status_t postStatus) {
  if (rt == NULL || postStatus == SYS_OK) return ACQ_APPLY_NONE;
  return apply_failure(rt, acquisition_not_sent_invalidates(postStatus));
}
