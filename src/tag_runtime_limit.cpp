#include "tag_runtime_limit.h"

#include <stddef.h>

bool tag_runtime_limit_take(tag_runtime_limit_t* lim, uint32_t nowMs, uint32_t intervalMs,
                            uint32_t* suppressedOut) {
  if (lim == NULL) {
    if (suppressedOut != NULL) *suppressedOut = 0u;
    return true;
  }

  if (lim->reported && (uint32_t)(nowMs - lim->lastReportMs) < intervalMs) {
    if (lim->suppressed < UINT32_MAX) lim->suppressed++;
    return false;
  }

  if (suppressedOut != NULL) *suppressedOut = lim->suppressed;
  lim->suppressed = 0u;
  lim->lastReportMs = nowMs;
  lim->reported = true;
  return true;
}
