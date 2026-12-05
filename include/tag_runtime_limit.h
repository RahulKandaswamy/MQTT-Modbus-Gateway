#ifndef TAG_RUNTIME_LIMIT_H
#define TAG_RUNTIME_LIMIT_H

/**
 * @file tag_runtime_limit.h
 * @brief Host-testable log rate limiter for the tag runtime (ISS-005).
 *
 * No Arduino / FreeRTOS dependencies. tag_runtime.cpp keeps one limiter per
 * log line under a spinlock and logs outside it.
 *
 * An "event" (e.g. a lock timeout) is reported at most once per interval; the
 * events in between are counted and handed to the next report, so the log
 * says how many were left out. The first event is always reported.
 *
 * Time is injected as uint32 milliseconds (millis()); intervals use unsigned
 * subtraction, so a millis() wrap between two events is handled. A gap of
 * more than 2^32 ms (49.7 days) between two events can look short and
 * suppress one report; the next one after the interval is reported.
 *
 * A zero-initialised limiter is valid (static storage needs no init call).
 */

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
  uint32_t lastReportMs; /* time of the last reported event */
  uint32_t suppressed;   /* events since then not reported (saturating) */
  bool reported;         /* an event was reported at least once */
} tag_runtime_limit_t;

/* Records an event at nowMs. Returns true if it should be reported now:
 * the first event, or at least intervalMs after the last report (intervalMs
 * 0 = always). On true, *suppressedOut (if not NULL) gets the number of
 * events not reported since the previous report, and the count restarts.
 * On false the event is counted (saturating at UINT32_MAX) and
 * *suppressedOut is not written. A NULL limiter reports every event
 * (true, *suppressedOut = 0). */
bool tag_runtime_limit_take(tag_runtime_limit_t* lim, uint32_t nowMs, uint32_t intervalMs,
                            uint32_t* suppressedOut);

#ifdef __cplusplus
}
#endif

#endif
