// Line limit for subscriber WARN lines. Pure; rules in include/subscriber_log_limit.h.

#include "subscriber_log_limit.h"

#include <stddef.h>
#include <string.h>

static bool window_ended(const subscriber_log_slot_t* s, uint32_t nowMs) {
  return s->lines == 0 || (uint32_t)(nowMs - s->windowStartMs) >= SUBSCRIBER_LOG_WINDOW_MS;
}

bool subscriber_log_slot_hit(subscriber_log_slot_t* s, uint32_t nowMs, uint32_t* notLoggedBefore) {
  if (notLoggedBefore != NULL) *notLoggedBefore = 0;
  if (s == NULL) return true;
  if (window_ended(s, nowMs)) {
    s->windowStartMs = nowMs;
    s->lines = 0;
  }
  if (s->lines < SUBSCRIBER_LOG_BURST) {
    s->lines++;
    if (notLoggedBefore != NULL) *notLoggedBefore = s->notLogged;
    s->notLogged = 0;
    return true;
  }
  if (s->notLogged != UINT32_MAX) s->notLogged++;
  return false;
}

bool subscriber_log_slot_take_flush(subscriber_log_slot_t* s, uint32_t nowMs, uint32_t* notLogged) {
  if (s == NULL || s->notLogged == 0 || !window_ended(s, nowMs)) return false;
  if (notLogged != NULL) *notLogged = s->notLogged;
  s->notLogged = 0;
  s->windowStartMs = nowMs;
  s->lines = 1;
  return true;
}

static subscriber_log_entry_t* find_entry(subscriber_log_limit_t* l, uint32_t key, uint32_t nowMs) {
  subscriber_log_entry_t* freeEntry = NULL;
  subscriber_log_entry_t* reusable = NULL;
  for (unsigned i = 0; i < SUBSCRIBER_LOG_SLOTS; i++) {
    subscriber_log_entry_t* e = &l->entry[i];
    if (e->used && e->key == key) return e;
    if (!e->used) {
      if (freeEntry == NULL) freeEntry = e;
    } else if (reusable == NULL && e->slot.notLogged == 0 && window_ended(&e->slot, nowMs)) {
      reusable = e;  // idle: nothing pending, its window is over
    }
  }
  subscriber_log_entry_t* e = freeEntry != NULL ? freeEntry : reusable;
  if (e != NULL) {
    memset(e, 0, sizeof(*e));
    e->used = true;
    e->key = key;
  }
  return e;
}

bool subscriber_log_limit_hit(subscriber_log_limit_t* l, uint32_t key, subscriber_cmd_result_t res,
                              uint32_t nowMs, uint32_t* notLoggedBefore) {
  if (notLoggedBefore != NULL) *notLoggedBefore = 0;
  if (l == NULL) return true;
  subscriber_log_entry_t* e = find_entry(l, key, nowMs);
  if (e == NULL) return true;  // all slots busy with pending counts: never hide
  bool log = subscriber_log_slot_hit(&e->slot, nowMs, notLoggedBefore);
  if (!log) e->lastResult = res;
  return log;
}

bool subscriber_log_limit_take_flush(subscriber_log_limit_t* l, uint32_t nowMs, uint32_t* key,
                                     uint32_t* notLogged, subscriber_cmd_result_t* lastResult) {
  if (l == NULL) return false;
  for (unsigned n = 0; n < SUBSCRIBER_LOG_SLOTS; n++) {
    unsigned i = (l->cursor + n) % SUBSCRIBER_LOG_SLOTS;
    subscriber_log_entry_t* e = &l->entry[i];
    if (!e->used) continue;
    uint32_t count = 0;
    if (subscriber_log_slot_take_flush(&e->slot, nowMs, &count)) {
      if (key != NULL) *key = e->key;
      if (notLogged != NULL) *notLogged = count;
      if (lastResult != NULL) *lastResult = e->lastResult;
      l->cursor = (uint8_t)((i + 1) % SUBSCRIBER_LOG_SLOTS);
      return true;
    }
  }
  return false;
}
