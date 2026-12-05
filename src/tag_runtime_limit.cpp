#include "tag_runtime_limit.h"

#include <stddef.h>

static void report_now(tag_runtime_limit_t* lim, uint32_t* suppressedOut) {
  if (suppressedOut != NULL) *suppressedOut = lim->suppressed;
  lim->suppressed = 0u;
  lim->reported = true;
}

static bool suppress(tag_runtime_limit_t* lim) {
  if (lim->suppressed < UINT32_MAX) lim->suppressed++;
  return false;
}

bool tag_runtime_limit_take(tag_runtime_limit_t* lim, uint32_t nowMs, uint32_t intervalMs,
                            uint32_t* suppressedOut) {
  if (lim == NULL) {
    if (suppressedOut != NULL) *suppressedOut = 0u;
    return true;
  }

  if (lim->reported) {
    // Callers read millis() before taking their spinlock, so two of them can
    // enter in the other order: an event slightly before the last report is
    // within the interval, and lastReportMs never moves backwards.
    uint32_t behindMs = lim->lastReportMs - nowMs;
    if (behindMs != 0u && behindMs <= TAG_RUNTIME_LIMIT_MAX_SKEW_MS) {
      if (intervalMs != 0u) return suppress(lim);
      report_now(lim, suppressedOut);  // interval 0: always report
      return true;
    }
    if ((uint32_t)(nowMs - lim->lastReportMs) < intervalMs) return suppress(lim);
  }

  report_now(lim, suppressedOut);
  lim->lastReportMs = nowMs;
  return true;
}
