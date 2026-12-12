#include "modbus_token.h"

#include <string.h>

bool modbus_token_encode(uint32_t tagId, bool isWrite, uint32_t* token) {
  if (token == NULL || tagId > TAG_ID_MAX) return false;
  *token = isWrite ? (tagId | MODBUS_TOKEN_WRITE_BIT) : tagId;
  return true;
}

uint32_t modbus_token_tag_id(uint32_t token) {
  return token & TAG_ID_MAX;
}

bool modbus_token_is_write(uint32_t token) {
  return (token & MODBUS_TOKEN_WRITE_BIT) != 0;
}

modbus_reply_route_t modbus_reply_route_data(bool isWrite, modbus_decode_result_t result) {
  if (isWrite) {
    return result == MODBUS_DECODE_WRITE_ECHO ? MODBUS_REPLY_WRITE_CONFIRMED
                                              : MODBUS_REPLY_WRITE_FAILED;
  }
  return result == MODBUS_DECODE_OK ? MODBUS_REPLY_POST_VALUE : MODBUS_REPLY_POST_FAILURE;
}

modbus_reply_route_t modbus_reply_route_error(bool isWrite) {
  return isWrite ? MODBUS_REPLY_WRITE_FAILED : MODBUS_REPLY_POST_FAILURE;
}

bool modbus_reply_route_posts(modbus_reply_route_t route) {
  return route == MODBUS_REPLY_POST_VALUE || route == MODBUS_REPLY_POST_FAILURE;
}

bool modbus_write_log_take(modbus_write_log_t* s, uint32_t tagId, uint32_t nowMs,
                           uint32_t* suppressed) {
  if (s == NULL) {
    if (suppressed != NULL) *suppressed = 0;
    return true;
  }

  modbus_write_log_slot_t* hit = NULL;
  modbus_write_log_slot_t* freeSlot = NULL;
  modbus_write_log_slot_t* oldest = NULL;
  uint32_t oldestAge = 0;
  for (uint32_t i = 0; i < MODBUS_WRITE_LOG_SLOTS; i++) {
    modbus_write_log_slot_t* e = &s->slot[i];
    if (!e->used) {
      if (freeSlot == NULL) freeSlot = e;
      continue;
    }
    if (e->tagId == tagId) {
      hit = e;
      break;
    }
    const uint32_t age = nowMs - e->lim.lastReportMs;  // wraps like millis()
    if (oldest == NULL || age > oldestAge) {
      oldest = e;
      oldestAge = age;
    }
  }

  if (hit == NULL) {
    hit = (freeSlot != NULL) ? freeSlot : oldest;
    memset(hit, 0, sizeof(*hit));  // a new tag: its first line is logged
    hit->used = true;
    hit->tagId = tagId;
  }
  return tag_runtime_limit_take(&hit->lim, nowMs, MODBUS_WRITE_LOG_INTERVAL_MS, suppressed);
}
