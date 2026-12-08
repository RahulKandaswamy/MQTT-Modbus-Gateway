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
 * F is an upper bound for a noisy line at a slow baud rate (11-bit
 * characters, a 512-byte request and a 512-byte reply whose bytes arrive just
 * before eModbus would end the frame); a real exchange is much shorter.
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
 * rate >= 1: at most about 8.2 h). */
#define MODBUS_LIVENESS_LIMIT_MAX_MS 0x7FFFFFFFu
/* A progress stamp up to this far AFTER nowMs is out of order, not a silence
 * of almost 2^32 ms: not stuck. Defensive: modbus_check_liveness() reads the
 * stamp before the time, so it never passes one. */
#define MODBUS_LIVENESS_MAX_SKEW_MS 60000u

/* F, the time on the wire for one request (eModbus 1.7.6 RTUutils):
 *   - send: the longest request plus the 3.5-character silent intervals
 *     around it (8 characters in all, rounded up);
 *   - receive: up to MODBUS_LIVENESS_REPLY_BYTES bytes (its buffer,
 *     BUFBLOCKSIZE; it stops there). It keeps reading while the gap after a
 *     byte is shorter than its silent interval (35 bit times, at least
 *     1750 us: calculateInterval) and polls with delay(1) between checks, so
 *     on a sparse noisy line each byte can take one character + one silent
 *     interval + one poll tick (1 ms at the 1000 Hz FreeRTOS tick).
 *   F = REQUEST_CHARS x 11 bits / baud
 *     + REPLY_BYTES x (11 bits / baud + max(35 bits / baud, 1750 us) + 1 ms)
 * The 35-bit interval mirrors eModbus (3.5 x 10-bit characters); the
 * characters themselves are counted at 11 bits. */
#define MODBUS_LIVENESS_REQUEST_CHARS (512u + 8u)
#define MODBUS_LIVENESS_REPLY_BYTES 512u
/* Bits per character, worst case of 8N1 (10), 8E1 / 8O1 / 8N2 (11). */
#define MODBUS_LIVENESS_BITS_PER_CHAR 11u
/* eModbus silent interval between frames: 35 bit times, at least 1750 us. */
#define MODBUS_LIVENESS_SILENT_BITS 35u
#define MODBUS_LIVENESS_SILENT_MIN_US 1750u
/* One delay(1) poll per received byte. */
#define MODBUS_LIVENESS_POLL_US 1000u
/* Baud rate assumed when 0 is given (not a valid config value): the slowest
 * rate in common use. Other values are used as they are: a rate below this
 * only makes the limit longer (a later restart, never a false one). */
#define MODBUS_LIVENESS_DEFAULT_SLOW_BAUD 300u

/* C: our callbacks' worst case, sized when on_modbus_error posted two events
 * (2 event post waits + 4 log lines). Since ISS-010 the callbacks post no
 * events and write at most 3 lines (a slave UP/DOWN line, the rate-limited
 * error or "reply rejected" line, a full acquisition queue line: 600 ms); the
 * old value is kept as margin, so the limit (and ADR 0014's 14.4 s) does not
 * change. A log line is a logger mutex wait plus one blocked HWCDC write
 * (2 x LOGGER_LOCK_TIMEOUT_MS); modbus_service.cpp checks it against the real
 * constant. */
#define MODBUS_LIVENESS_EVENT_POST_WAIT_MS 500u
#define MODBUS_LIVENESS_LOG_LINE_MS 200u
#define MODBUS_LIVENESS_CALLBACK_MS \
  (2u * MODBUS_LIVENESS_EVENT_POST_WAIT_MS + 4u * MODBUS_LIVENESS_LOG_LINE_MS)

/* I: oldest an idle stamp can be when the next request is queued: the
 * dispatcher checks once per loop pass, and its longest gap between two
 * passes must stay within this (static_assert in protocol_dispatcher.cpp). */
#define MODBUS_LIVENESS_IDLE_STAMP_MAX_AGE_MS 3000u

/* F in ms (formula above), rounded up; baudrate 0:
 * MODBUS_LIVENESS_DEFAULT_SLOW_BAUD. 64-bit, no overflow for any input.
 * 115200 baud: 1507 ms; 19200: 2037; 9600: 3562; 1200: 24906; 300: 98086;
 * 1: 29272512 (8.1 h). */
uint32_t modbus_liveness_frame_ms(uint32_t baudrate);

/* Longest silence allowed while requests are pending:
 *   max(MODBUS_LIVENESS_TIMEOUTS x timeoutMs + modbus_liveness_frame_ms(baudrate)
 *       + MODBUS_LIVENESS_CALLBACK_MS + MODBUS_LIVENESS_IDLE_STAMP_MAX_AGE_MS,
 *       MODBUS_LIVENESS_MIN_MS)
 * clamped to MODBUS_LIVENESS_LIMIT_MAX_MS. 64-bit, saturating: no overflow.
 * 9600 baud, timeout 2000: 14362 ms. */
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
