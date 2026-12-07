#include "modbus_liveness.h"

uint32_t modbus_liveness_frame_ms(uint32_t baudrate) {
  if (baudrate == 0) baudrate = MODBUS_LIVENESS_DEFAULT_SLOW_BAUD;
  const uint64_t baud = baudrate;

  // Everything in microseconds x baud, so one division rounds it all:
  // characters: bits x 1e6; silent interval: max(35 bits x 1e6, 1750 us x baud);
  // poll: 1000 us x baud. Largest at baud = UINT32_MAX: about 6e15, fits.
  const uint64_t chars =
      (uint64_t)(MODBUS_LIVENESS_REQUEST_CHARS + MODBUS_LIVENESS_REPLY_BYTES) *
      MODBUS_LIVENESS_BITS_PER_CHAR * 1000000u;
  uint64_t silent = (uint64_t)MODBUS_LIVENESS_SILENT_BITS * 1000000u;
  const uint64_t silentMin = (uint64_t)MODBUS_LIVENESS_SILENT_MIN_US * baud;
  if (silent < silentMin) silent = silentMin;
  const uint64_t usTimesBaud = chars + (uint64_t)MODBUS_LIVENESS_REPLY_BYTES * silent +
                               (uint64_t)MODBUS_LIVENESS_REPLY_BYTES * MODBUS_LIVENESS_POLL_US * baud;

  const uint64_t div = 1000u * baud;  // us x baud -> ms
  // At most 29272512 (baud rate 1): always fits.
  return (uint32_t)((usTimesBaud + div - 1u) / div);
}

uint32_t modbus_liveness_limit_ms(uint32_t timeoutMs, uint32_t baudrate) {
  // 64-bit: 3 x UINT32_MAX + every other term fits.
  uint64_t limit = (uint64_t)timeoutMs * MODBUS_LIVENESS_TIMEOUTS;
  limit += modbus_liveness_frame_ms(baudrate);
  limit += MODBUS_LIVENESS_CALLBACK_MS;
  limit += MODBUS_LIVENESS_IDLE_STAMP_MAX_AGE_MS;
  if (limit < MODBUS_LIVENESS_MIN_MS) limit = MODBUS_LIVENESS_MIN_MS;
  if (limit > MODBUS_LIVENESS_LIMIT_MAX_MS) limit = MODBUS_LIVENESS_LIMIT_MAX_MS;
  return (uint32_t)limit;
}

bool modbus_liveness_stuck(uint32_t nowMs, uint32_t lastProgressMs, uint32_t pendingCount,
                           uint32_t timeoutMs, uint32_t baudrate) {
  if (pendingCount == 0) return false;  // idle bus: healthy

  // A stamp 1..MODBUS_LIVENESS_MAX_SKEW_MS after nowMs is newer progress,
  // not a silence of almost 2^32 ms.
  const uint32_t ahead = lastProgressMs - nowMs;
  if (ahead != 0 && ahead <= MODBUS_LIVENESS_MAX_SKEW_MS) return false;

  const uint32_t silence = nowMs - lastProgressMs;
  return silence > modbus_liveness_limit_ms(timeoutMs, baudrate);
}
