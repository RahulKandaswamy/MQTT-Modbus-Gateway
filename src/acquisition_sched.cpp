#include "acquisition_sched.h"

#include <stddef.h>
#include <string.h>

void acquisition_sched_reset(acquisition_tag_sched_t* s) {
  if (s == NULL) return;
  s->sinceMs = 0u;
  s->pending = false;
  s->skipped = false;
}

void acquisition_pending_set(acquisition_tag_sched_t* s, uint32_t nowMs) {
  if (s == NULL) return;
  s->sinceMs = nowMs;
  s->pending = true;
}

void acquisition_pending_clear(acquisition_tag_sched_t* s) {
  if (s == NULL) return;
  s->pending = false;
}

bool acquisition_pending_active(acquisition_tag_sched_t* s, uint32_t nowMs, uint32_t timeoutMs) {
  if (s == NULL || !s->pending) return false;
  if ((uint32_t)(nowMs - s->sinceMs) > timeoutMs) {
    s->pending = false;  // no answer within the timeout: allow a new read
    return false;
  }
  return true;
}

acquisition_read_action_t acquisition_plan_read(acquisition_tag_sched_t* s, uint32_t nowMs,
                                                uint32_t pendingTimeoutMs,
                                                acquisition_poll_fn_t decide, void* ctx) {
  if (s != NULL) s->skipped = false;
  if (acquisition_pending_active(s, nowMs, pendingTimeoutMs)) return ACQ_READ_WAIT;

  const modbus_poll_t d = (decide != NULL) ? decide(ctx) : MODBUS_POLL;
  if (d == MODBUS_SKIP) {
    if (s != NULL) s->skipped = true;
    return ACQ_READ_SKIP;
  }
  return ACQ_READ_SEND;  // POLL, PROBE, or an unknown value
}

bool acquisition_take_skipped(acquisition_tag_sched_t* s) {
  if (s == NULL) return false;
  const bool skipped = s->skipped;
  s->skipped = false;
  return skipped;
}

void acquisition_slave_set_clear(acquisition_slave_set_t* set) {
  if (set == NULL) return;
  memset(set->bits, 0, sizeof(set->bits));
}

void acquisition_slave_set_add(acquisition_slave_set_t* set, uint8_t slaveId) {
  if (set == NULL) return;
  set->bits[slaveId >> 3] = (uint8_t)(set->bits[slaveId >> 3] | (1u << (slaveId & 7u)));
}

bool acquisition_slave_set_has(const acquisition_slave_set_t* set, uint8_t slaveId) {
  if (set == NULL) return false;
  return (set->bits[slaveId >> 3] & (1u << (slaveId & 7u))) != 0u;
}

bool acquisition_slave_set_empty(const acquisition_slave_set_t* set) {
  if (set == NULL) return true;
  for (size_t i = 0; i < sizeof(set->bits); i++) {
    if (set->bits[i] != 0u) return false;
  }
  return true;
}

bool acquisition_down_sweep_due(const acquisition_down_sweep_t* s, uint32_t generation) {
  if (s == NULL) return true;
  return !s->swept || s->generation != generation;
}

void acquisition_down_sweep_done(acquisition_down_sweep_t* s, uint32_t generation) {
  if (s == NULL) return;
  s->generation = generation;
  s->swept = true;
}

bool acquisition_down_sweep_hits(const tag_config_t* tag, const acquisition_slave_set_t* down) {
  if (tag == NULL || down == NULL) return false;
  if (tag->source != TAG_SOURCE_MODBUS) return false;
  return acquisition_slave_set_has(down, tag->sourceConfig.modbus.slaveId);
}
