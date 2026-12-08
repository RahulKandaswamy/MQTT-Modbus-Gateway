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
    case MODBUS_ERR_SERVER_ID_MISMATCH:
    case MODBUS_ERR_PACKET_LENGTH_ERROR:
    case MODBUS_ERR_TCP_HEAD_MISMATCH:
    case MODBUS_ERR_ASCII_FRAME_ERR:
    case MODBUS_ERR_ASCII_CRC_ERR:
    case MODBUS_ERR_ASCII_INVALID_CHAR:
    case MODBUS_ERR_UNDEFINED_ERROR:
      return MODBUS_OUTCOME_BAD_REPLY;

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
          h->downCount--;
          h->generation++;
          t.change = MODBUS_HEALTH_CAME_UP;
          t.downForMs = elapsed_ms(nowMs, s->downSinceMs, NULL);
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
          h->downCount++;
          h->generation++;
          s->downSinceMs = nowMs;
          s->probeFromMs = nowMs;
          s->probePeriodMs = MODBUS_SLAVE_PROBE_FIRST_MS;
          t.change = MODBUS_HEALTH_WENT_DOWN;
          t.failCount = s->failStreak;
          t.failCode = failCode;
          t.failKind = outcome;
          t.probeMs = s->probePeriodMs;
        }
        break;

      case MODBUS_OUTCOME_LOCAL:
      default:
        break;  // never reached the bus: nothing known about the slave
    }
  }

  t.allDown = modbus_health_all_down(h);
  if (out != NULL) *out = t;
}

modbus_poll_t modbus_health_decide(modbus_health_t* h, uint8_t slaveId, uint32_t nowMs) {
  modbus_slave_health_t* s = find(h, slaveId);
  if (s == NULL || !s->down) return MODBUS_POLL;

  bool outOfOrder = false;
  const uint32_t e = elapsed_ms(nowMs, s->probeFromMs, &outOfOrder);
  if (outOfOrder || e < s->probePeriodMs) return MODBUS_SKIP;

  // This read is the probe; the next one is due a doubled period from now.
  s->probeFromMs = nowMs;
  s->probePeriodMs = (s->probePeriodMs > MODBUS_SLAVE_PROBE_MAX_MS / 2u)
                         ? MODBUS_SLAVE_PROBE_MAX_MS
                         : s->probePeriodMs * 2u;
  return MODBUS_PROBE;
}

bool modbus_health_is_down(const modbus_health_t* h, uint8_t slaveId) {
  const modbus_slave_health_t* s = find_const(h, slaveId);
  return s != NULL && s->down;
}

bool modbus_health_all_down(const modbus_health_t* h) {
  if (h == NULL) return false;
  return h->count > 0u && h->untracked == 0u && h->downCount == h->count;
}

uint32_t modbus_health_generation(const modbus_health_t* h) {
  return (h == NULL) ? 0u : h->generation;
}
