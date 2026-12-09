#include "acquisition_age.h"

#include <stddef.h>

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

void acquisition_expiry_clear(acquisition_expiry_t* e) {
  if (e == NULL) return;
  e->oldestMs = 0u;
  e->armed = false;
}

void acquisition_expiry_note(acquisition_expiry_t* e, uint32_t tsMs, uint32_t nowMs) {
  if (e == NULL) return;
  if (!e->armed || (uint32_t)(nowMs - tsMs) > (uint32_t)(nowMs - e->oldestMs)) {
    e->oldestMs = tsMs;
    e->armed = true;
  }
}

bool acquisition_expiry_due(const acquisition_expiry_t* e, uint32_t nowMs, uint32_t maxAgeMs) {
  if (e == NULL) return true;
  return e->armed && acquisition_value_stale(nowMs, e->oldestMs, maxAgeMs);
}

bool acquisition_expire_tag(tag_runtime_t* rt, acquisition_expiry_t* e, uint32_t nowMs,
                            uint32_t maxAgeMs) {
  if (rt == NULL || !rt->valid) return false;
  if (!acquisition_value_stale(nowMs, rt->timestamp, maxAgeMs)) {
    acquisition_expiry_note(e, rt->timestamp, nowMs);
    return false;
  }
  rt->valid = false;
  return true;
}
