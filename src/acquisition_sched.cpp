#include "acquisition_sched.h"

#include <stddef.h>
#include <string.h>

// acquisition_slave_set_t.bits is filled by modbus_take_went_down() directly.
static_assert(sizeof(((acquisition_slave_set_t*)0)->bits) == MODBUS_SLAVE_BITMAP_BYTES,
              "slave set must have the layout of the modbus went-down bitmap");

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

void acquisition_slave_set_merge(acquisition_slave_set_t* dst, const acquisition_slave_set_t* src) {
  if (dst == NULL || src == NULL) return;
  for (size_t i = 0; i < sizeof(dst->bits); i++) {
    dst->bits[i] = (uint8_t)(dst->bits[i] | src->bits[i]);
  }
}

bool acquisition_down_sweep_due(const acquisition_down_sweep_t* s, uint32_t generation) {
  if (s == NULL) return true;
  return !s->swept || s->generation != generation || !acquisition_slave_set_empty(&s->wentDown);
}

void acquisition_down_sweep_done(acquisition_down_sweep_t* s, uint32_t generation) {
  if (s == NULL) return;
  s->generation = generation;
  s->swept = true;
  acquisition_slave_set_clear(&s->wentDown);
}

void acquisition_down_sweep_restart(acquisition_down_sweep_t* s) {
  if (s == NULL) return;
  s->swept = false;
}

bool acquisition_down_sweep_hits(const tag_config_t* tag, const acquisition_slave_set_t* down) {
  if (tag == NULL || down == NULL) return false;
  if (tag->source != TAG_SOURCE_MODBUS) return false;
  return acquisition_slave_set_has(down, tag->sourceConfig.modbus.slaveId);
}

void acquisition_down_sweep_targets(const acquisition_down_sweep_t* s, acquisition_tag_at_fn_t tagAt,
                                    uint16_t count, acquisition_slave_down_fn_t isDown, void* ctx,
                                    acquisition_slave_set_t* out) {
  if (out == NULL) return;
  acquisition_slave_set_clear(out);
  if (s != NULL) acquisition_slave_set_merge(out, &s->wentDown);
  if (tagAt == NULL || isDown == NULL) return;

  acquisition_slave_set_t seen;
  acquisition_slave_set_clear(&seen);
  for (uint16_t i = 0; i < count; i++) {
    const tag_config_t* tag = tagAt(i);
    if (tag == NULL || tag->source != TAG_SOURCE_MODBUS) continue;
    const uint8_t slaveId = tag->sourceConfig.modbus.slaveId;
    if (acquisition_slave_set_has(&seen, slaveId)) continue;
    acquisition_slave_set_add(&seen, slaveId);
    if (isDown(slaveId, ctx)) acquisition_slave_set_add(out, slaveId);
  }
}

bool acquisition_down_sweep_invalidate(tag_runtime_t* rt, const acquisition_slave_set_t* targets) {
  if (rt == NULL || targets == NULL || !rt->valid) return false;
  if (!acquisition_down_sweep_hits(rt->config, targets)) return false;
  rt->valid = false;
  return true;
}
