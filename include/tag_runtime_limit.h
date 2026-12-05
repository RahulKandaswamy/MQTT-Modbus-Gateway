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
 * subtraction, so a millis() wrap between two events is handled.
 *
 * Out of order: callers read millis() before taking the spinlock around this
 * call, so two callers can enter in the other order and the second one
 * carries a time slightly before the last report. An event up to
 * TAG_RUNTIME_LIMIT_MAX_SKEW_MS before the last report counts as within the
 * interval (suppressed; reported only when intervalMs is 0), and lastReportMs
 * never moves backwards. Farther back it is taken as a forward gap of almost
 * 2^32 ms and reported (a plain signed compare would instead suppress every
 * event for up to 24.8 days after a quiet period of that length).
 *
 * Long gaps: 2^32 ms is 49.7 days. If the time since the last report is
 * within 2^32 ms - TAG_RUNTIME_LIMIT_MAX_SKEW_MS .. 2^32 ms + intervalMs,
 * events look out of order or short and are suppressed (counted); the first
 * one after that window is reported.
 *
 * A zero-initialised limiter is valid (static storage needs no init call).
 */

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* An event time up to this far before the last report is out of order, not
 * a millis() wrap (see above). Far more than the time between a caller's
 * millis() read and its spinlock, even when preempted. */
#define TAG_RUNTIME_LIMIT_MAX_SKEW_MS 60000u

typedef struct {
  uint32_t lastReportMs; /* time of the last reported event */
  uint32_t suppressed;   /* events since then not reported (saturating) */
  bool reported;         /* an event was reported at least once */
} tag_runtime_limit_t;

/* Records an event at nowMs. Returns true if it should be reported now:
 * the first event, or at least intervalMs after the last report (intervalMs
 * 0 = always); an out-of-order event (up to TAG_RUNTIME_LIMIT_MAX_SKEW_MS
 * before the last report) counts as within the interval and does not change
 * lastReportMs. On true, *suppressedOut (if not NULL) gets the number of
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
