#ifndef ACQUISITION_AGE_H
#define ACQUISITION_AGE_H

/**
 * @file acquisition_age.h
 * @brief Host-testable value age limit of the acquisition engine (ISS-043).
 *
 * No Arduino / FreeRTOS dependencies. acquisition.cpp computes the limit once
 * in acquisition_init() and, once per scan pass, marks every valid tag whose
 * last good read is older than it invalid. A tag that gets no reply at all
 * (request never sent, reply dropped, eModbus worker hung) then stops being
 * published instead of repeating its last value forever.
 *
 * Time is uint32 milliseconds (millis()); ages use unsigned subtraction, so a
 * millis() wrap (every 49.7 days) between the last good read and the check is
 * handled.
 */

#include <stdbool.h>
#include <stdint.h>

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

#ifdef __cplusplus
}
#endif

#endif
