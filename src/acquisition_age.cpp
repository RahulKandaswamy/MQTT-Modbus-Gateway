#include "acquisition_age.h"

uint32_t acquisition_max_age_ms(uint32_t scanIntervalMs, uint16_t readTagCount,
                                uint32_t modbusTimeoutMs) {
  // 64-bit: 3 x UINT32_MAX and 65536 x UINT32_MAX + UINT32_MAX both fit.
  uint64_t age = (uint64_t)scanIntervalMs * ACQUISITION_MAX_AGE_SCANS;
  if (age < ACQUISITION_MAX_AGE_MIN_MS) age = ACQUISITION_MAX_AGE_MIN_MS;

  uint64_t busyBus = ((uint64_t)readTagCount + 1u) * modbusTimeoutMs + scanIntervalMs;
  if (busyBus > age) age = busyBus;

  if (age > ACQUISITION_MAX_AGE_LIMIT_MS) age = ACQUISITION_MAX_AGE_LIMIT_MS;
  return (uint32_t)age;
}

bool acquisition_value_stale(uint32_t nowMs, uint32_t lastGoodMs, uint32_t maxAgeMs) {
  return (uint32_t)(nowMs - lastGoodMs) > maxAgeMs;
}
