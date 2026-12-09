#include "modbus_health.h"

#include <stddef.h>
#include <string.h>

modbus_outcome_t modbus_health_classify_error(uint8_t errorCode) {
  switch (errorCode) {
    // The slave answered with an exception: alive.
    case MODBUS_ERR_ILLEGAL_FUNCTION:
    case MODBUS_ERR_ILLEGAL_DATA_ADDRESS:
    case MODBUS_ERR_ILLEGAL_DATA_VALUE:
    case MODBUS_ERR_SERVER_DEVICE_FAILURE:
    case MODBUS_ERR_ACKNOWLEDGE:
    case MODBUS_ERR_SERVER_DEVICE_BUSY:
    case MODBUS_ERR_NEGATIVE_ACKNOWLEDGE:
    case MODBUS_ERR_MEMORY_PARITY_ERROR:
      return MODBUS_OUTCOME_REFUSED;

    // Nobody answered (a gateway's 0A / 0B say its target did not).
    case MODBUS_ERR_GATEWAY_PATH_UNAVAIL:
    case MODBUS_ERR_GATEWAY_TARGET_NO_RESP:
    case MODBUS_ERR_TIMEOUT:
    case MODBUS_ERR_IP_CONNECTION_FAILED:
      return MODBUS_OUTCOME_NO_REPLY;

    // Something arrived, but not a usable answer from this slave.
    case MODBUS_ERR_CRC_ERROR:
    case MODBUS_ERR_FC_MISMATCH:
    case MODBUS_ERR_PACKET_LENGTH_ERROR:
    case MODBUS_ERR_TCP_HEAD_MISMATCH:
    case MODBUS_ERR_ASCII_FRAME_ERR:
    case MODBUS_ERR_ASCII_CRC_ERR:
    case MODBUS_ERR_ASCII_INVALID_CHAR:
    case MODBUS_ERR_UNDEFINED_ERROR:
      return MODBUS_OUTCOME_BAD_REPLY;

    // A valid frame from another slave: on RTU usually a late reply of an
    // earlier request landing in this one's window. Says nothing about the
    // slave that was asked.
    case MODBUS_ERR_SERVER_ID_MISMATCH:
      return MODBUS_OUTCOME_NEUTRAL;

    // Never on the bus (refused before sending), or not an error at all.
    case MODBUS_ERR_SUCCESS:
    case MODBUS_ERR_INVALID_SERVER:
    case MODBUS_ERR_PARAMETER_COUNT_ERROR:
    case MODBUS_ERR_PARAMETER_LIMIT_ERROR:
    case MODBUS_ERR_REQUEST_QUEUE_FULL:
    case MODBUS_ERR_ILLEGAL_IP_OR_PORT:
    case MODBUS_ERR_EMPTY_MESSAGE:
    case MODBUS_ERR_BROADCAST_ERROR:
      return MODBUS_OUTCOME_LOCAL;

    default:
      // Below 0xE0 only an exception reply carries the code (eModbus's own
      // codes start at 0xE0): the slave answered. From 0xE0 up an unknown
      // library error: treated as a communication error.
      return (errorCode < MODBUS_ERR_TIMEOUT) ? MODBUS_OUTCOME_REFUSED : MODBUS_OUTCOME_BAD_REPLY;
  }
}

modbus_outcome_t modbus_health_classify_decode(modbus_decode_result_t result) {
  if (result == MODBUS_DECODE_OK || result == MODBUS_DECODE_WRITE_ECHO) return MODBUS_OUTCOME_ANSWER;
  // Exception, SHORT, BYTECOUNT, NOT_FINITE, ... (and unknown values): a
  // reply arrived and eModbus already checked its CRC, server ID and fc.
  return MODBUS_OUTCOME_REFUSED;
}

/* Table and reasons in modbus_health.h ("fail kind"). Written out per code
 * rather than derived from the outcome, so every code has an explicit row;
 * test_modbus_fail_kind checks both against each other. */
bool modbus_fail_is_temporary_error(uint8_t errorCode) {
  switch (errorCode) {
    // No answer this time.
    case MODBUS_ERR_TIMEOUT:
    case MODBUS_ERR_GATEWAY_PATH_UNAVAIL:
    case MODBUS_ERR_GATEWAY_TARGET_NO_RESP:
    case MODBUS_ERR_IP_CONNECTION_FAILED:
    // Noise or a broken frame.
    case MODBUS_ERR_CRC_ERROR:
    case MODBUS_ERR_FC_MISMATCH:
    case MODBUS_ERR_PACKET_LENGTH_ERROR:
    case MODBUS_ERR_TCP_HEAD_MISMATCH:
    case MODBUS_ERR_ASCII_FRAME_ERR:
    case MODBUS_ERR_ASCII_CRC_ERR:
    case MODBUS_ERR_ASCII_INVALID_CHAR:
    // Another slave's late reply in this request's window.
    case MODBUS_ERR_SERVER_ID_MISMATCH:
    // The slave says "try later".
    case MODBUS_ERR_ACKNOWLEDGE:
    case MODBUS_ERR_SERVER_DEVICE_BUSY:
    // The eModbus queue drains.
    case MODBUS_ERR_REQUEST_QUEUE_FULL:
      return true;

    // Refusing exceptions (01-04, 07, 08, others below 0xE0), requests the
    // library refuses for good, UNDEFINED_ERROR and unknown codes.
    default:
      return false;
  }
}

bool modbus_fail_is_temporary_decode(modbus_decode_result_t result) {
  // The slave answered and the answer is not a value (or it is a value):
  // never a reason to keep the old one.
  (void)result;
  return false;
}

bool modbus_fail_is_temporary_local(modbus_local_cause_t cause) {
  switch (cause) {
    case MODBUS_LOCAL_LOCK_TIMEOUT:
    case MODBUS_LOCAL_UNLOCK_FAILED:
      return true;
    case MODBUS_LOCAL_NOT_INITIALISED:
    case MODBUS_LOCAL_BAD_REQUEST:
    case MODBUS_LOCAL_READ_REFUSED:
    default:
      return false;
  }
}

bool modbus_health_fail_temporary(const modbus_health_t* h, const tag_config_t* tag,
                                  bool temporary) {
  if (!temporary || h == NULL || tag == NULL || tag->source != TAG_SOURCE_MODBUS) return false;
  // An untracked slave never goes DOWN: only the max age would bound a held
  // value, so its failures are final.
  return modbus_health_is_tracked(h, tag->sourceConfig.modbus.slaveId);
}

const char* modbus_health_error_name(uint8_t errorCode) {
  switch (errorCode) {
    case MODBUS_ERR_SUCCESS:                return "SUCCESS";
    case MODBUS_ERR_ILLEGAL_FUNCTION:       return "ILLEGAL_FUNCTION";
    case MODBUS_ERR_ILLEGAL_DATA_ADDRESS:   return "ILLEGAL_DATA_ADDRESS";
    case MODBUS_ERR_ILLEGAL_DATA_VALUE:     return "ILLEGAL_DATA_VALUE";
    case MODBUS_ERR_SERVER_DEVICE_FAILURE:  return "SERVER_DEVICE_FAILURE";
    case MODBUS_ERR_ACKNOWLEDGE:            return "ACKNOWLEDGE";
    case MODBUS_ERR_SERVER_DEVICE_BUSY:     return "SERVER_DEVICE_BUSY";
    case MODBUS_ERR_NEGATIVE_ACKNOWLEDGE:   return "NEGATIVE_ACKNOWLEDGE";
    case MODBUS_ERR_MEMORY_PARITY_ERROR:    return "MEMORY_PARITY_ERROR";
    case MODBUS_ERR_GATEWAY_PATH_UNAVAIL:   return "GATEWAY_PATH_UNAVAIL";
    case MODBUS_ERR_GATEWAY_TARGET_NO_RESP: return "GATEWAY_TARGET_NO_RESP";
    case MODBUS_ERR_TIMEOUT:                return "TIMEOUT";
    case MODBUS_ERR_INVALID_SERVER:         return "INVALID_SERVER";
    case MODBUS_ERR_CRC_ERROR:              return "CRC_ERROR";
    case MODBUS_ERR_FC_MISMATCH:            return "FC_MISMATCH";
    case MODBUS_ERR_SERVER_ID_MISMATCH:     return "SERVER_ID_MISMATCH";
    case MODBUS_ERR_PACKET_LENGTH_ERROR:    return "PACKET_LENGTH_ERROR";
    case MODBUS_ERR_PARAMETER_COUNT_ERROR:  return "PARAMETER_COUNT_ERROR";
    case MODBUS_ERR_PARAMETER_LIMIT_ERROR:  return "PARAMETER_LIMIT_ERROR";
    case MODBUS_ERR_REQUEST_QUEUE_FULL:     return "REQUEST_QUEUE_FULL";
    case MODBUS_ERR_ILLEGAL_IP_OR_PORT:     return "ILLEGAL_IP_OR_PORT";
    case MODBUS_ERR_IP_CONNECTION_FAILED:   return "IP_CONNECTION_FAILED";
    case MODBUS_ERR_TCP_HEAD_MISMATCH:      return "TCP_HEAD_MISMATCH";
    case MODBUS_ERR_EMPTY_MESSAGE:          return "EMPTY_MESSAGE";
    case MODBUS_ERR_ASCII_FRAME_ERR:        return "ASCII_FRAME_ERR";
    case MODBUS_ERR_ASCII_CRC_ERR:          return "ASCII_CRC_ERR";
    case MODBUS_ERR_ASCII_INVALID_CHAR:     return "ASCII_INVALID_CHAR";
    case MODBUS_ERR_BROADCAST_ERROR:        return "BROADCAST_ERROR";
    case MODBUS_ERR_UNDEFINED_ERROR:        return "UNDEFINED_ERROR";
    default:
      return (errorCode < MODBUS_ERR_TIMEOUT) ? "EXCEPTION" : "UNKNOWN";
  }
}

bool modbus_health_tag_tracked(const tag_config_t* tag) {
  if (tag == NULL || tag->source != TAG_SOURCE_MODBUS) return false;
  if (tag->access == TAG_ACCESS_WRITE_ONLY) return false;
  const uint8_t fc = tag->sourceConfig.modbus.functionCode;
  return modbus_is_read_fc(fc) && modbus_read_type_supported(tag->dataType, fc);
}

bool modbus_health_next_probe_tag(modbus_health_tag_at_fn tagAt, uint16_t count, uint8_t slaveId,
                                  bool hasAfter, uint32_t afterTagId, uint32_t* outTagId) {
  if (tagAt == NULL || outTagId == NULL) return false;
  bool haveFirst = false;
  uint32_t first = 0;
  bool afterSeen = false;
  for (uint16_t i = 0; i < count; i++) {
    const tag_config_t* tag = tagAt(i);
    if (!modbus_health_tag_tracked(tag) || tag->sourceConfig.modbus.slaveId != slaveId) continue;
    if (afterSeen) {  // the first tracked tag of the slave after the last probe
      *outTagId = tag->tagId;
      return true;
    }
    if (!haveFirst) {
      haveFirst = true;
      first = tag->tagId;
    }
    if (hasAfter && tag->tagId == afterTagId) afterSeen = true;
  }
  if (!haveFirst) return false;
  *outTagId = first;  // wrap, no last probe, or its tag is not among them
  return true;
}

void modbus_health_reset(modbus_health_t* h) {
  if (h == NULL) return;
  memset(h, 0, sizeof(*h));
}

static modbus_slave_health_t* find(modbus_health_t* h, uint8_t slaveId) {
  if (h == NULL) return NULL;
  uint8_t s = h->slot[slaveId];
  if (s == 0u || s > h->count) return NULL;
  return &h->slave[s - 1u];
}

static const modbus_slave_health_t* find_const(const modbus_health_t* h, uint8_t slaveId) {
  return find(const_cast<modbus_health_t*>(h), slaveId);
}

bool modbus_health_add_slave(modbus_health_t* h, uint8_t slaveId) {
  if (h == NULL) return false;
  if (find(h, slaveId) != NULL) return true;
  if (h->count >= MODBUS_HEALTH_MAX_SLAVES) {
    const uint8_t bit = (uint8_t)(1u << (slaveId & 7u));
    if ((h->untrackedBits[slaveId >> 3] & bit) == 0u) {
      h->untrackedBits[slaveId >> 3] |= bit;
      h->untracked++;
    }
    return false;
  }
  modbus_slave_health_t* s = &h->slave[h->count];
  memset(s, 0, sizeof(*s));
  s->slaveId = slaveId;
  h->count++;
  h->slot[slaveId] = h->count;
  return true;
}

/* nowMs - fromMs, or 0 if nowMs is up to MODBUS_HEALTH_MAX_SKEW_MS before
 * fromMs (out of order). */
static uint32_t elapsed_ms(uint32_t nowMs, uint32_t fromMs, bool* outOfOrder) {
  const uint32_t e = nowMs - fromMs;
  const bool ooo = (e != 0u) && (e > UINT32_MAX - MODBUS_HEALTH_MAX_SKEW_MS);
  if (outOfOrder != NULL) *outOfOrder = ooo;
  return ooo ? 0u : e;
}

/* Per-slave log limit for one change at nowMs: log now (with the number of
 * changes not logged since the last line) or count it. */
static void log_limit(modbus_slave_health_t* s, uint32_t nowMs, modbus_health_transition_t* t) {
  if (!s->logEver || elapsed_ms(nowMs, s->logLastMs, NULL) >= MODBUS_HEALTH_LOG_INTERVAL_MS) {
    t->log = true;
    t->notLogged = s->logSuppressed;
    s->logSuppressed = 0u;
    s->logLastMs = nowMs;
    s->logEver = true;
  } else {
    t->log = false;
    if (s->logSuppressed < UINT16_MAX) s->logSuppressed++;
  }
}

void modbus_health_record(modbus_health_t* h, uint8_t slaveId, modbus_outcome_t outcome,
                          uint8_t failCode, uint32_t nowMs, modbus_health_transition_t* out) {
  modbus_health_transition_t t;
  memset(&t, 0, sizeof(t));
  t.change = MODBUS_HEALTH_NO_CHANGE;
  t.slaveId = slaveId;

  modbus_slave_health_t* s = find(h, slaveId);
  if (s != NULL) {
    switch (outcome) {
      case MODBUS_OUTCOME_ANSWER:
      case MODBUS_OUTCOME_REFUSED:
        s->failStreak = 0u;
        if (s->down) {
          s->down = false;
          s->probeOut = false;
          h->downCount--;
          h->generation++;
          t.change = MODBUS_HEALTH_CAME_UP;
          t.downForMs = elapsed_ms(nowMs, s->downSinceMs, NULL);
          log_limit(s, nowMs, &t);
        }
        break;

      case MODBUS_OUTCOME_NO_REPLY:
      case MODBUS_OUTCOME_BAD_REPLY:
        if (s->failStreak < UINT8_MAX) s->failStreak++;
        s->lastFailCode = failCode;
        s->lastFailKind = outcome;
        // While DOWN a failure changes nothing else: the probe period is
        // advanced when a probe is handed out (modbus_health_decide), so late
        // failures of requests queued before the transition do not stretch it.
        if (!s->down && s->failStreak >= MODBUS_SLAVE_DOWN_AFTER) {
          s->down = true;
          s->probeOut = false;
          h->downCount++;
          h->generation++;
          s->downSinceMs = nowMs;
          s->probeFromMs = nowMs;
          s->probePeriodMs = MODBUS_SLAVE_PROBE_FIRST_MS;
          h->wentDownBits[slaveId >> 3] |= (uint8_t)(1u << (slaveId & 7u));  // latch (ISS-048)
          t.change = MODBUS_HEALTH_WENT_DOWN;
          t.failCount = s->failStreak;
          t.failCode = failCode;
          t.failKind = outcome;
          t.probeMs = s->probePeriodMs;
          log_limit(s, nowMs, &t);
        }
        break;

      case MODBUS_OUTCOME_LOCAL:
      case MODBUS_OUTCOME_NEUTRAL:
      default:
        break;  // nothing known about the slave
    }
  }

  t.allDown = modbus_health_all_down(h);
  if (out != NULL) *out = t;
}

bool modbus_health_probe_due(const modbus_health_t* h, uint8_t slaveId, uint32_t nowMs,
                             bool* hasLast, uint32_t* lastTagId) {
  const modbus_slave_health_t* s = find_const(h, slaveId);
  if (s == NULL || !s->down) return false;
  bool outOfOrder = false;
  const uint32_t e = elapsed_ms(nowMs, s->probeFromMs, &outOfOrder);
  if (outOfOrder || e < s->probePeriodMs) return false;
  if (hasLast != NULL) *hasLast = s->hasLastProbe;
  if (lastTagId != NULL) *lastTagId = s->lastProbeTagId;
  return true;
}

modbus_poll_t modbus_health_decide(modbus_health_t* h, uint8_t slaveId, uint32_t tagId,
                                   uint32_t nextTagId, uint32_t nowMs) {
  modbus_slave_health_t* s = find(h, slaveId);
  if (s == NULL || !s->down) return MODBUS_POLL;

  bool outOfOrder = false;
  const uint32_t e = elapsed_ms(nowMs, s->probeFromMs, &outOfOrder);
  if (outOfOrder || e < s->probePeriodMs) return MODBUS_SKIP;
  // Due: the tag next in the rotation takes it, or any tag once it has
  // waited the grace time (the next one's read is still pending).
  // probePeriodMs <= MODBUS_SLAVE_PROBE_MAX_MS: no overflow.
  if (tagId != nextTagId && e < s->probePeriodMs + MODBUS_SLAVE_PROBE_GRACE_MS) return MODBUS_SKIP;

  // This read is the probe; the next one is due a doubled period from now.
  s->probeOut = true;
  s->prevProbeFromMs = s->probeFromMs;
  s->prevProbePeriodMs = s->probePeriodMs;
  s->prevHasLastProbe = s->hasLastProbe;
  s->prevLastProbeTagId = s->lastProbeTagId;
  s->hasLastProbe = true;
  s->lastProbeTagId = tagId;
  s->probeFromMs = nowMs;
  s->probePeriodMs = (s->probePeriodMs > MODBUS_SLAVE_PROBE_MAX_MS / 2u)
                         ? MODBUS_SLAVE_PROBE_MAX_MS
                         : s->probePeriodMs * 2u;
  return MODBUS_PROBE;
}

modbus_poll_t modbus_health_decide_tag(modbus_health_t* h, const tag_config_t* tag,
                                       uint32_t nextTagId, uint32_t nowMs) {
  // A tag whose read never reaches the bus must not take (and lose) a probe.
  if (!modbus_health_tag_tracked(tag)) return MODBUS_POLL;
  return modbus_health_decide(h, tag->sourceConfig.modbus.slaveId, tag->tagId, nextTagId, nowMs);
}

bool modbus_health_probe_cancel(modbus_health_t* h, uint8_t slaveId, uint32_t tagId) {
  modbus_slave_health_t* s = find(h, slaveId);
  if (s == NULL || !s->down || !s->probeOut) return false;
  if (!s->hasLastProbe || s->lastProbeTagId != tagId) return false;
  s->probeOut = false;
  s->probeFromMs = s->prevProbeFromMs;
  s->probePeriodMs = s->prevProbePeriodMs;
  s->hasLastProbe = s->prevHasLastProbe;
  s->lastProbeTagId = s->prevLastProbeTagId;
  return true;
}

bool modbus_health_take_deferred_log(modbus_health_t* h, uint32_t nowMs, modbus_health_log_t* out) {
  if (h == NULL || out == NULL || h->count == 0u) return false;
  for (uint8_t k = 0; k < h->count; k++) {
    const uint8_t idx = (uint8_t)((h->logCursor + k) % h->count);
    modbus_slave_health_t* s = &h->slave[idx];
    if (s->logSuppressed == 0u) continue;
    if (elapsed_ms(nowMs, s->logLastMs, NULL) < MODBUS_HEALTH_LOG_INTERVAL_MS) continue;
    memset(out, 0, sizeof(*out));
    out->slaveId = s->slaveId;
    out->down = s->down;
    out->notLogged = s->logSuppressed;
    out->failCode = s->lastFailCode;
    out->failKind = s->lastFailKind;
    s->logSuppressed = 0u;
    s->logLastMs = nowMs;
    s->logEver = true;
    h->logCursor = (uint8_t)((idx + 1u) % h->count);
    return true;
  }
  return false;
}

bool modbus_health_is_down(const modbus_health_t* h, uint8_t slaveId) {
  const modbus_slave_health_t* s = find_const(h, slaveId);
  return s != NULL && s->down;
}

bool modbus_health_is_tracked(const modbus_health_t* h, uint8_t slaveId) {
  return find_const(h, slaveId) != NULL;
}

bool modbus_health_take_went_down(modbus_health_t* h, uint8_t out[MODBUS_SLAVE_BITMAP_BYTES]) {
  if (h == NULL || out == NULL) return false;
  bool any = false;
  for (unsigned i = 0; i < MODBUS_SLAVE_BITMAP_BYTES; i++) {
    if (h->wentDownBits[i] == 0u) continue;
    out[i] |= h->wentDownBits[i];
    h->wentDownBits[i] = 0u;
    any = true;
  }
  return any;
}

bool modbus_health_all_down(const modbus_health_t* h) {
  if (h == NULL) return false;
  return h->count > 0u && h->untracked == 0u && h->downCount == h->count;
}

uint32_t modbus_health_generation(const modbus_health_t* h) {
  return (h == NULL) ? 0u : h->generation;
}

modbus_bus_event_t modbus_bus_event_next(const modbus_bus_event_state_t* s, bool allDown,
                                         uint32_t nowMs) {
  if (s == NULL || allDown == s->downPosted) return MODBUS_BUS_EVENT_NONE;
  if (s->retryWait && elapsed_ms(nowMs, s->failMs, NULL) < MODBUS_BUS_EVENT_RETRY_MS) {
    return MODBUS_BUS_EVENT_NONE;
  }
  return allDown ? MODBUS_BUS_EVENT_DOWN : MODBUS_BUS_EVENT_UP;
}

void modbus_bus_event_result(modbus_bus_event_state_t* s, modbus_bus_event_t ev, bool posted,
                             uint32_t nowMs) {
  if (s == NULL || ev == MODBUS_BUS_EVENT_NONE) return;
  if (posted) {
    s->downPosted = (ev == MODBUS_BUS_EVENT_DOWN);
    s->retryWait = false;
  } else {
    s->retryWait = true;
    s->failMs = nowMs;
  }
}
