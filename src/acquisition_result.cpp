#include "acquisition_result.h"

bool acquisition_read_fail_invalidates(sys_status_t status, bool temporary) {
  if (status == SYS_OK) return false;  // not a failure
  return !temporary;
}

bool acquisition_not_sent_invalidates(sys_status_t postStatus) {
  if (postStatus == SYS_OK) return false;        // posted: not a failure
  if (postStatus == SYS_ERR_BUSY) return false;  // dispatcher queue full: keep
  return true;
}
