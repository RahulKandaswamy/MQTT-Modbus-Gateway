#include "modbus_liveness.h"

uint32_t modbus_liveness_frame_ms(uint32_t baudrate) {
  if (baudrate == 0) baudrate = MODBUS_LIVENESS_DEFAULT_SLOW_BAUD;
  const uint64_t bitMs =
      (uint64_t)MODBUS_LIVENESS_FRAME_CHARS * MODBUS_LIVENESS_BITS_PER_CHAR * 1000u;
  // At most 11352000 (baud rate 1): always fits.
  return (uint32_t)((bitMs + baudrate - 1u) / baudrate);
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
