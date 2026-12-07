#ifndef MODBUS_LIVENESS_H
#define MODBUS_LIVENESS_H

/**
 * @file modbus_liveness.h
 * @brief Host-testable "eModbus worker hung" rule (ISS-043).
 *
 * No Arduino / FreeRTOS dependencies. modbus_service.cpp keeps the time of
 * the last progress of the eModbus worker and modbus_check_liveness() (run
 * from the protocol dispatcher task) asks this rule whether the worker is
 * stuck; if so the gateway restarts.
 *
 * Why the rule holds: eModbus handles one request at a time, and each one
 * ends in onData or onError: send the request, wait at most the response
 * timeout for the first reply byte, read the reply (at most 512 bytes), call
 * our callback. A live worker therefore cannot stay silent longer than that
 * while requests wait in its queue.
 *
 * Progress = the start of any onData / onError callback, and any check that
 * finds no request pending (an idle bus is healthy: without this, the first
 * request after a long idle period would look stuck).
 *
 * Longest legitimate silence while requests are pending (T = response
 * timeout, F = frame time, C = callback, I = idle stamp age, constants below):
 *   - busy bus: from the start of one callback to the start of the next:
 *     C (rest of that callback) + F + T;
 *   - first request after an idle check: I (until the dispatcher queues it)
 *     + F + T. C and I never add up: a request stays pending until its
 *     callback has returned, so an idle stamp is never taken during one.
 *   W = T + F + max(C, I)
 * The limit is
 *   L = max(3 x T + F + C + I, MODBUS_LIVENESS_MIN_MS)
 * which is W plus a margin of 2 x T + min(C, I) (at least 1.8 s, for
 * scheduling: the worker shares core 0 with Wi-Fi), or the floor.
 * F is an upper bound for a babbling line at a slow baud rate (11-bit
 * characters, a 512-byte reply); a real reply is much shorter.
 *
 * Time is uint32 milliseconds (millis()); the silence uses unsigned
 * subtraction, so a millis() wrap (every 49.7 days) is handled.
 */

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Response timeouts in the limit (2 of them are margin). */
#define MODBUS_LIVENESS_TIMEOUTS 3u
/* Lower bound of the limit: a short timeout on a fast bus does not restart
 * the gateway on a hiccup. */
#define MODBUS_LIVENESS_MIN_MS 10000u
/* Upper bound of the limit (2^31 - 1 ms): keeps it far from the out-of-order
 * window below. Not reached with config values (timeout <= 65535 ms, baud
 * rate >= 1: at most about 3.2 h). */
#define MODBUS_LIVENESS_LIMIT_MAX_MS 0x7FFFFFFFu
/* A progress stamp up to this far AFTER nowMs is out of order (the check read
 * its time before a callback wrote a newer stamp), not a silence of almost
 * 2^32 ms: not stuck. */
#define MODBUS_LIVENESS_MAX_SKEW_MS 60000u

/* F: characters on the wire for one request: the longest request and the
 * longest reply eModbus reads (its receive buffer, BUFBLOCKSIZE 512 in
 * RTUutils::receive, ends a reply there), plus the 3.5-character silent
 * intervals before sending and after the reply (8 in all, rounded up). */
#define MODBUS_LIVENESS_FRAME_CHARS (2u * 512u + 8u)
/* Bits per character, worst case of 8N1 (10), 8E1 / 8O1 / 8N2 (11). */
#define MODBUS_LIVENESS_BITS_PER_CHAR 11u
/* Baud rate assumed when 0 is given (not a valid config value): the slowest
 * rate in common use. Other values are used as they are: a rate below this
 * only makes the limit longer (a later restart, never a false one). */
#define MODBUS_LIVENESS_DEFAULT_SLOW_BAUD 300u

/* C: our callbacks' worst case (on_modbus_error): two event_post() calls
 * (NETWORK_DOWN, SYSTEM_FAULT) that each wait up to the event post wait and
 * log a line on failure, its own "Modbus error" line and a full acquisition
 * queue line: 2 waits + 4 log lines. A log line is a logger mutex wait plus
 * one blocked HWCDC write (2 x LOGGER_LOCK_TIMEOUT_MS); modbus_service.cpp
 * checks both against the real constants. on_modbus_data is shorter (one
 * event_post, at most 3 lines). */
#define MODBUS_LIVENESS_EVENT_POST_WAIT_MS 500u
#define MODBUS_LIVENESS_LOG_LINE_MS 200u
#define MODBUS_LIVENESS_CALLBACK_MS \
  (2u * MODBUS_LIVENESS_EVENT_POST_WAIT_MS + 4u * MODBUS_LIVENESS_LOG_LINE_MS)

/* I: oldest an idle stamp can be when the next request is queued: the
 * dispatcher checks once per loop pass, and its longest gap between two
 * passes must stay within this (static_assert in protocol_dispatcher.cpp). */
#define MODBUS_LIVENESS_IDLE_STAMP_MAX_AGE_MS 3000u

/* F in ms: MODBUS_LIVENESS_FRAME_CHARS x MODBUS_LIVENESS_BITS_PER_CHAR x 1000
 * / baudrate, rounded up (baudrate 0: MODBUS_LIVENESS_DEFAULT_SLOW_BAUD).
 * 9600 baud: 1183 ms; 1200: 9460 ms; 300: 37840 ms; 1: 11352000 ms. */
uint32_t modbus_liveness_frame_ms(uint32_t baudrate);

/* Longest silence allowed while requests are pending:
 *   max(MODBUS_LIVENESS_TIMEOUTS x timeoutMs + modbus_liveness_frame_ms(baudrate)
 *       + MODBUS_LIVENESS_CALLBACK_MS + MODBUS_LIVENESS_IDLE_STAMP_MAX_AGE_MS,
 *       MODBUS_LIVENESS_MIN_MS)
 * clamped to MODBUS_LIVENESS_LIMIT_MAX_MS. 64-bit, saturating: no overflow.
 * 9600 baud, timeout 2000: 11983 ms. */
uint32_t modbus_liveness_limit_ms(uint32_t timeoutMs, uint32_t baudrate);

/* True if the worker is stuck: pendingCount > 0 and the silence
 * (uint32_t)(nowMs - lastProgressMs) is longer than
 * modbus_liveness_limit_ms(timeoutMs, baudrate). Exactly at the limit is not
 * stuck. Never stuck with no request pending (idle bus), nor when
 * lastProgressMs is up to MODBUS_LIVENESS_MAX_SKEW_MS after nowMs (out of
 * order). */
bool modbus_liveness_stuck(uint32_t nowMs, uint32_t lastProgressMs, uint32_t pendingCount,
                           uint32_t timeoutMs, uint32_t baudrate);

#ifdef __cplusplus
}
#endif

#endif
