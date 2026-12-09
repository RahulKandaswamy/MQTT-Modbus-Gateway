#ifndef ACQUISITION_AGE_H
#define ACQUISITION_AGE_H

/**
 * @file acquisition_age.h
 * @brief Host-testable value age limit of the acquisition engine (ISS-043).
 *
 * No Arduino / FreeRTOS dependencies. acquisition.cpp computes the limit once
 * in acquisition_init() and, once per scan pass, marks every valid tag whose
 * last good read is older than it invalid. A tag that gets no reply at all
 * (request never sent, reply dropped, eModbus worker hung) or only temporary
 * failures (timeouts, broken frames: they keep the value and do not refresh
 * its age, ISS-048, acquisition_result.h) then stops being published instead
 * of repeating its last value forever.
 *
 * Time is uint32 milliseconds (millis()); ages use unsigned subtraction, so a
 * millis() wrap (every 49.7 days) between the last good read and the check is
 * handled.
 */

#include <stdbool.h>
#include <stdint.h>
#include "tag_runtime_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* A value may miss this many scans before it becomes invalid. */
#define ACQUISITION_MAX_AGE_SCANS 3u
/* Lower bound of the age limit: a fast scan does not invalidate a value on a
 * short hiccup. */
#define ACQUISITION_MAX_AGE_MIN_MS 10000u
/* Upper bound of the age limit (2^31 - 1 ms, 24.8 days): the wrap-safe age
 * compare is only meaningful for ages well below 2^32 ms. Reached only with
 * scan intervals of days. */
#define ACQUISITION_MAX_AGE_LIMIT_MS 0x7FFFFFFFu

/* Age after which a value with no new good read becomes invalid:
 *   max(ACQUISITION_MAX_AGE_SCANS x scanIntervalMs,
 *       ACQUISITION_MAX_AGE_MIN_MS,
 *       (readTagCount + 1) x modbusTimeoutMs + scanIntervalMs)
 * clamped to ACQUISITION_MAX_AGE_LIMIT_MS. The last term is the legitimate
 * worst case on a busy bus: a live tag's reply waits behind the other reads of
 * its scan, each of which may take the full Modbus timeout, and its previous
 * reply may have come at once; the extra timeout is the margin for one
 * pending write (MQTT command) or scan jitter. readTagCount = tags read over
 * Modbus.
 * Computed in 64 bits: no overflow for any input. */
uint32_t acquisition_max_age_ms(uint32_t scanIntervalMs, uint16_t readTagCount,
                                uint32_t modbusTimeoutMs);

/* True if a value last read good at lastGoodMs is older than maxAgeMs at
 * nowMs: (uint32_t)(nowMs - lastGoodMs) > maxAgeMs. Exactly maxAgeMs old is
 * not stale. Wrap-safe for real ages below 2^32 ms; a lastGoodMs after nowMs
 * reads as an age of almost 2^32 ms (stale). */
bool acquisition_value_stale(uint32_t nowMs, uint32_t lastGoodMs, uint32_t maxAgeMs);

/* Oldest-value tracker: lets the acquisition task skip the full stale check
 * (runtime lock + every tag) on loop passes where no value can be stale yet.
 *
 * Invariant kept by the caller: if no value is valid, or `armed` is true and
 * oldestMs is at least as old as every valid value's last good read. Then
 * "some valid value is stale" implies acquisition_expiry_due() (never a missed
 * expiry; a due check that finds nothing is only wasted work).
 *  - A good read at tsMs: acquisition_expiry_note(e, tsMs, tsMs). Keeps an
 *    older oldestMs; arms the tracker at tsMs if it was empty.
 *  - A value becoming invalid: nothing to do (the invariant still holds).
 *  - After a full check: acquisition_expiry_clear(), then
 *    acquisition_expiry_note(e, ts, now) for every value still valid.
 * Single-task use (no locking inside). A zero-initialised tracker is empty. */
typedef struct {
  uint32_t oldestMs; /* last good read of the oldest tracked value */
  bool armed;        /* false: no valid value tracked */
} acquisition_expiry_t;

/* Forgets every tracked value. NULL is ignored. */
void acquisition_expiry_clear(acquisition_expiry_t* e);

/* Tracks a valid value last read good at tsMs; nowMs is the time of the call
 * (ages are compared as nowMs - tsMs, wrap-safe). Keeps the older of tsMs and
 * the tracked oldestMs. NULL is ignored. */
void acquisition_expiry_note(acquisition_expiry_t* e, uint32_t tsMs, uint32_t nowMs);

/* True if the oldest tracked value is stale at nowMs
 * (acquisition_value_stale(nowMs, oldestMs, maxAgeMs)); false when empty.
 * NULL returns true (check, rather than miss an expiry). */
bool acquisition_expiry_due(const acquisition_expiry_t* e, uint32_t nowMs, uint32_t maxAgeMs);

/* One tag of the full stale check (acquisition_expire_stale, under the
 * runtime lock, after acquisition_expiry_clear(e)): a valid value whose last
 * good read (rt->timestamp) is older than maxAgeMs at nowMs is marked invalid
 * and true returned (timestamp, value and changed kept); a valid value still
 * fresh is tracked in e (acquisition_expiry_note(e, rt->timestamp, nowMs)).
 * An invalid value, or NULL rt: false, nothing changed. NULL e: the fresh
 * value is not tracked. */
bool acquisition_expire_tag(tag_runtime_t* rt, acquisition_expiry_t* e, uint32_t nowMs,
                            uint32_t maxAgeMs);

#ifdef __cplusplus
}
#endif

#endif
