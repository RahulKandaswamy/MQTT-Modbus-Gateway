#include "modbus_write_log.h"

#include <stdio.h>
#include <string.h>

static modbus_write_value_t unknown_value(void) {
  modbus_write_value_t v;
  memset(&v, 0, sizeof(v));
  v.known = false;
  return v;
}

static uint32_t sat_inc(uint32_t n) {
  return n == UINT32_MAX ? n : n + 1u;
}

/* ------------------------------------------------------------ written values */

static modbus_write_value_t value_of(tag_type_t type, const tag_value_t* value) {
  modbus_write_value_t v = unknown_value();
  if (value == NULL) return v;
  v.type = type;
  v.known = true;
  switch (type) {
    case TAG_BOOL:    v.v.b = value->bv; break;
    case TAG_UINT16:  v.v.u16 = value->u16v; break;
    case TAG_INT16:   v.v.i16 = value->i16v; break;
    case TAG_UINT32:  v.v.u32 = value->u32v; break;
    case TAG_INT32:   v.v.i32 = value->i32v; break;
    case TAG_FLOAT32: v.v.f32 = value->f32v; break;
    default:          v = unknown_value(); break;
  }
  return v;
}

void modbus_write_values_sent(modbus_write_values_t* q, uint32_t tagId, tag_type_t type,
                              const tag_value_t* value) {
  if (q == NULL) return;
  // Once anything was only counted, later writes are counted too, so the
  // ring (older) always ends before the counted ones (newer).
  if (q->overflow > 0 || q->count >= MODBUS_WRITE_VALUES_DEPTH) {
    q->overflow = sat_inc(q->overflow);
    return;
  }
  const uint8_t i = (uint8_t)((q->head + q->count) % MODBUS_WRITE_VALUES_DEPTH);
  q->ring[i].tagId = tagId;
  q->ring[i].value = value_of(type, value);
  q->count++;
}

void modbus_write_values_unsent(modbus_write_values_t* q) {
  if (q == NULL) return;
  if (q->overflow > 0) {
    q->overflow--;
  } else if (q->count > 0) {
    q->count--;  // the newest entry
  }
}

modbus_write_value_t modbus_write_values_result(modbus_write_values_t* q, uint32_t tagId) {
  if (q == NULL) return unknown_value();
  if (q->count > 0) {
    const modbus_write_sent_t e = q->ring[q->head];
    q->head = (uint8_t)((q->head + 1u) % MODBUS_WRITE_VALUES_DEPTH);
    q->count--;
    return e.tagId == tagId ? e.value : unknown_value();
  }
  if (q->overflow > 0) q->overflow--;
  return unknown_value();
}

/* ------------------------------------------------------------ line limit */

static modbus_write_log_slot_t* slot_for(modbus_write_log_t* s, uint32_t tagId, uint32_t nowMs) {
  modbus_write_log_slot_t* freeSlot = NULL;
  modbus_write_log_slot_t* oldest = NULL;
  uint32_t oldestAge = 0;
  for (uint32_t i = 0; i < MODBUS_WRITE_LOG_SLOTS; i++) {
    modbus_write_log_slot_t* e = &s->slot[i];
    if (!e->used) {
      if (freeSlot == NULL) freeSlot = e;
      continue;
    }
    if (e->tagId == tagId) return e;
    if (e->notLoggedFail > 0) continue;  // a hidden failure keeps its slot
    const uint32_t age = nowMs - e->windowStartMs;
    if (oldest == NULL || age > oldestAge) {
      oldest = e;
      oldestAge = age;
    }
  }
  modbus_write_log_slot_t* e = (freeSlot != NULL) ? freeSlot : oldest;
  if (e == NULL) return NULL;
  memset(e, 0, sizeof(*e));
  e->used = true;
  e->tagId = tagId;
  return e;
}

modbus_write_line_t modbus_write_log_result(modbus_write_log_t* s, uint32_t tagId, bool failed,
                                            const modbus_write_value_t* value, uint8_t failCode,
                                            bool failIsDecode, uint32_t nowMs) {
  modbus_write_line_t out;
  memset(&out, 0, sizeof(out));
  out.log = true;
  if (s == NULL) return out;

  modbus_write_log_slot_t* e = slot_for(s, tagId, nowMs);
  if (e == NULL) return out;  // every slot holds a hidden failure: never hide this one

  if (e->lines == 0 || nowMs - e->windowStartMs >= MODBUS_WRITE_LOG_INTERVAL_MS) {
    e->windowStartMs = nowMs;
    e->lines = 0;
  }
  if (e->lines < MODBUS_WRITE_LOG_BURST) {
    e->lines++;
    out.notLoggedFail = e->notLoggedFail;
    out.notLoggedOk = e->notLoggedOk;
    out.lastNotLoggedFailed = e->lastNotLoggedFailed;
    e->notLoggedFail = 0;
    e->notLoggedOk = 0;
    e->lastNotLoggedFailed = false;
    return out;
  }

  out.log = false;
  if (failed) {
    e->notLoggedFail = sat_inc(e->notLoggedFail);
    e->failValue = (value != NULL) ? *value : unknown_value();
    e->failCode = failCode;
    e->failIsDecode = failIsDecode;
  } else {
    e->notLoggedOk = sat_inc(e->notLoggedOk);
  }
  e->lastNotLoggedFailed = failed;
  return out;
}

bool modbus_write_log_take_flush(modbus_write_log_t* s, uint32_t nowMs, modbus_write_flush_t* out) {
  if (s == NULL || out == NULL) return false;
  for (uint32_t n = 0; n < MODBUS_WRITE_LOG_SLOTS; n++) {
    const uint32_t i = (s->cursor + n) % MODBUS_WRITE_LOG_SLOTS;
    modbus_write_log_slot_t* e = &s->slot[i];
    if (!e->used || e->notLoggedFail == 0) continue;
    if (nowMs - e->windowStartMs < MODBUS_WRITE_LOG_INTERVAL_MS) continue;  // a line may still follow
    out->tagId = e->tagId;
    out->notLoggedFail = e->notLoggedFail;
    out->notLoggedOk = e->notLoggedOk;
    out->lastNotLoggedFailed = e->lastNotLoggedFailed;
    out->failValue = e->failValue;
    out->failCode = e->failCode;
    out->failIsDecode = e->failIsDecode;
    e->notLoggedFail = 0;
    e->notLoggedOk = 0;
    e->lastNotLoggedFailed = false;
    e->windowStartMs = nowMs;
    e->lines = 1;
    s->cursor = (uint8_t)((i + 1u) % MODBUS_WRITE_LOG_SLOTS);
    return true;
  }
  return false;
}

/* ------------------------------------------------------------ text */

const char* modbus_write_value_text(const modbus_write_value_t* value, char* buf, size_t len) {
  if (buf == NULL || len == 0) return buf;
  if (value == NULL || !value->known) {
    snprintf(buf, len, "?");
    return buf;
  }
  switch (value->type) {
    case TAG_BOOL:    snprintf(buf, len, "%s", value->v.b ? "1" : "0"); break;
    case TAG_UINT16:  snprintf(buf, len, "%u", (unsigned)value->v.u16); break;
    case TAG_INT16:   snprintf(buf, len, "%d", (int)value->v.i16); break;
    case TAG_UINT32:  snprintf(buf, len, "%lu", (unsigned long)value->v.u32); break;
    case TAG_INT32:   snprintf(buf, len, "%ld", (long)value->v.i32); break;
    case TAG_FLOAT32: snprintf(buf, len, "%g", (double)value->v.f32); break;
    default:          snprintf(buf, len, "?"); break;
  }
  buf[len - 1u] = '\0';  // some host C libraries do not terminate a truncated snprintf
  return buf;
}

const char* modbus_write_not_logged_text(uint32_t notLoggedFail, uint32_t notLoggedOk,
                                         bool lastNotLoggedFailed, char* buf, size_t len) {
  if (buf == NULL || len == 0) return buf;
  if (notLoggedFail == 0 && notLoggedOk == 0) {
    buf[0] = '\0';
    return buf;
  }
  snprintf(buf, len,
           " (not logged since the last line for this tag: %lu failed, %lu confirmed, "
           "the last one %s)",
           (unsigned long)notLoggedFail, (unsigned long)notLoggedOk,
           lastNotLoggedFailed ? "failed" : "confirmed");
  buf[len - 1u] = '\0';
  return buf;
}
