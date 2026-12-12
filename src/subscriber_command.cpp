// MQTT write command decision (ISS-013, ADR 0019). Pure: no Arduino/FreeRTOS,
// host-tested in test/test_subscriber_command. Rules: include/subscriber_command.h.

#include "subscriber_command.h"

#include <ArduinoJson.h>
#include <float.h>
#include <math.h>
#include <string.h>

namespace {

// Feeds exactly `len` bytes to ArduinoJson and remembers how many it consumed,
// so the bytes after the document can be checked (ArduinoJson stops after the
// first complete value and ignores the rest: {"value":1}{"value":2} would
// otherwise pass as 1).
struct CountingReader {
  const char* p;
  size_t len;
  size_t pos;

  int read() {
    if (pos >= len) return -1;
    return (unsigned char)p[pos++];
  }

  size_t readBytes(char* buf, size_t n) {
    size_t left = len - pos;
    size_t k = n < left ? n : left;
    memcpy(buf, p + pos, k);
    pos += k;
    return k;
  }
};

bool is_json_space(char c) {
  return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

void clear_detail(char* detail, size_t detailLen) {
  if (detail != NULL && detailLen > 0) detail[0] = '\0';
}

void set_detail(char* detail, size_t detailLen, JsonVariantConst v) {
  if (detail == NULL || detailLen == 0) return;
  size_t n = serializeJson(v, detail, detailLen);
  if (n >= detailLen) n = detailLen - 1;
  detail[n] = '\0';
}

bool is_key_end(char c) {
  return is_json_space(c) || c == ':' || c == ',' || c == '}';
}

bool key_is_value(const char* k, size_t n) {
  return n == 5 && memcmp(k, "value", 5) == 0;
}

// Number of "value" members in a payload that ArduinoJson has already parsed
// as a flat object (nesting limit 1). Needed because ArduinoJson keeps only the
// last of duplicated keys, so {"value":1,"value":70000} would silently become
// 70000 while other readers of the same message may see 1. Accepts the same
// key forms as ArduinoJson: "double", 'single' (escapes decoded by ArduinoJson
// itself) and unquoted keys.
unsigned count_value_keys(const char* p, size_t len) {
  size_t i = 0;
  while (i < len && p[i] != '{') i++;
  i++;
  unsigned count = 0;
  while (i < len) {
    while (i < len && (is_json_space(p[i]) || p[i] == ',')) i++;
    if (i >= len || p[i] == '}') break;

    // key
    if (p[i] == '"' || p[i] == '\'') {
      char q = p[i];
      size_t start = i;
      bool escaped = false;
      i++;
      while (i < len && p[i] != q) {
        if (p[i] == '\\') { escaped = true; i++; }
        i++;
      }
      i++;  // closing quote
      if (i > len) break;
      if (!escaped) {
        if (key_is_value(p + start + 1, i - start - 2)) count++;
      } else {
        JsonDocument k;
        if (!deserializeJson(k, p + start, i - start) && k.is<JsonString>()) {
          JsonString s = k.as<JsonString>();
          if (key_is_value(s.c_str(), s.size())) count++;
        } else {
          count++;  // cannot decode: count it, so the command is rejected rather than guessed
        }
      }
    } else {
      size_t start = i;
      while (i < len && !is_key_end(p[i])) i++;
      if (key_is_value(p + start, i - start)) count++;
    }

    // ':' then the scalar value (a quoted string or a bare token)
    while (i < len && (is_json_space(p[i]) || p[i] == ':')) i++;
    if (i < len && (p[i] == '"' || p[i] == '\'')) {
      char q = p[i++];
      while (i < len && p[i] != q) {
        if (p[i] == '\\') i++;
        i++;
      }
      i++;
    } else {
      while (i < len && !is_key_end(p[i])) i++;
    }
  }
  return count;
}

bool is_number(JsonVariantConst v) {
  // is<double>() is true for every JSON number (integer or not), false for
  // bool, string, null.
  return !v.is<bool>() && v.is<double>();
}

// An integer value in [lo, hi]. 5.0 counts as 5; 5.5 is NOT_INTEGER.
subscriber_cmd_result_t to_integer(JsonVariantConst v, int64_t lo, int64_t hi, int64_t* res) {
  if (!is_number(v)) return SUBSCRIBER_CMD_WRONG_TYPE;
  if (v.is<int64_t>()) {
    int64_t x = v.as<int64_t>();
    if (x < lo || x > hi) return SUBSCRIBER_CMD_OUT_OF_RANGE;
    *res = x;
    return SUBSCRIBER_CMD_OK;
  }
  if (v.is<uint64_t>()) return SUBSCRIBER_CMD_OUT_OF_RANGE;  // > INT64_MAX
  double d = v.as<double>();
  if (!isfinite(d)) return SUBSCRIBER_CMD_OUT_OF_RANGE;
  if (d != trunc(d)) return SUBSCRIBER_CMD_NOT_INTEGER;
  // lo/hi are 32-bit bounds here: exact as double.
  if (d < (double)lo || d > (double)hi) return SUBSCRIBER_CMD_OUT_OF_RANGE;
  *res = (int64_t)d;
  return SUBSCRIBER_CMD_OK;
}

subscriber_cmd_result_t convert(tag_type_t type, JsonVariantConst v, tag_value_t* out) {
  int64_t i = 0;
  subscriber_cmd_result_t r;
  switch (type) {
    case TAG_BOOL:
      if (v.is<bool>()) {
        out->bv = v.as<bool>();
        return SUBSCRIBER_CMD_OK;
      }
      if (!is_number(v)) return SUBSCRIBER_CMD_WRONG_TYPE;
      {
        double d = v.as<double>();
        if (d == 0.0) { out->bv = false; return SUBSCRIBER_CMD_OK; }
        if (d == 1.0) { out->bv = true; return SUBSCRIBER_CMD_OK; }
      }
      return SUBSCRIBER_CMD_OUT_OF_RANGE;

    case TAG_UINT16:
      r = to_integer(v, 0, UINT16_MAX, &i);
      if (r == SUBSCRIBER_CMD_OK) out->u16v = (uint16_t)i;
      return r;

    case TAG_INT16:
      r = to_integer(v, INT16_MIN, INT16_MAX, &i);
      if (r == SUBSCRIBER_CMD_OK) out->i16v = (int16_t)i;
      return r;

    case TAG_UINT32:
      r = to_integer(v, 0, UINT32_MAX, &i);
      if (r == SUBSCRIBER_CMD_OK) out->u32v = (uint32_t)i;
      return r;

    case TAG_INT32:
      r = to_integer(v, INT32_MIN, INT32_MAX, &i);
      if (r == SUBSCRIBER_CMD_OK) out->i32v = (int32_t)i;
      return r;

    case TAG_FLOAT32: {
      if (!is_number(v)) return SUBSCRIBER_CMD_WRONG_TYPE;
      double d = v.as<double>();
      if (!isfinite(d) || fabs(d) > (double)FLT_MAX) return SUBSCRIBER_CMD_OUT_OF_RANGE;
      float f = (float)d;
      if (d != 0.0 && f == 0.0f) return SUBSCRIBER_CMD_OUT_OF_RANGE;  // underflow
      // -0.0 (also -1e-400, which the parser already rounds to -0.0) is written
      // as +0.0: a slave reading the register pair as an integer would
      // otherwise see 0x80000000.
      if (f == 0.0f) f = 0.0f;
      out->f32v = f;
      return SUBSCRIBER_CMD_OK;
    }

    case TAG_STRING:
    default:
      return SUBSCRIBER_CMD_UNSUPPORTED_TYPE;
  }
}

}  // namespace

subscriber_cmd_result_t subscriber_command_decode(const tag_config_t* tag, bool retained,
                                                  const char* payload, size_t len,
                                                  tag_value_t* out, char* detail,
                                                  size_t detailLen) {
  clear_detail(detail, detailLen);
  if (tag == NULL || payload == NULL || out == NULL) return SUBSCRIBER_CMD_INVALID_PARAM;

  if (tag->topicType != TAG_TOPIC_TYPE_SUBSCRIBE) return SUBSCRIBER_CMD_NOT_COMMAND_TAG;
  if (tag->access != TAG_ACCESS_WRITE_ONLY) return SUBSCRIBER_CMD_NOT_WRITABLE;

  // ADR 0019: a retained command is old; decided before looking at the payload.
  if (retained && !tag->acceptRetained) return SUBSCRIBER_CMD_IGNORED_RETAINED;

  if (len > SUBSCRIBER_CMD_MAX_PAYLOAD_LEN) return SUBSCRIBER_CMD_TOO_LONG;
  // A NUL inside means the bytes are not one JSON text (and a C-string view of
  // them would be cut short).
  if (memchr(payload, '\0', len) != NULL) return SUBSCRIBER_CMD_INVALID_JSON;

  if (tag->dataType == TAG_STRING || tag->dataType < TAG_BOOL || tag->dataType > TAG_FLOAT32) {
    return SUBSCRIBER_CMD_UNSUPPORTED_TYPE;
  }

  // Keep only "value"; nesting limit 1 = the top-level object, no object or
  // array inside it. Heap use is bounded by the (<= 511 byte) payload.
  JsonDocument filter;
  filter["value"] = true;
  if (filter.overflowed()) return SUBSCRIBER_CMD_NO_MEMORY;

  JsonDocument doc;
  CountingReader reader = {payload, len, 0};
  DeserializationError err = deserializeJson(doc, reader, DeserializationOption::Filter(filter),
                                             DeserializationOption::NestingLimit(1));
  if (err == DeserializationError::NoMemory) return SUBSCRIBER_CMD_NO_MEMORY;
  if (err) return SUBSCRIBER_CMD_INVALID_JSON;

  for (size_t i = reader.pos; i < len; i++) {
    if (!is_json_space(payload[i])) return SUBSCRIBER_CMD_INVALID_JSON;
  }

  if (!doc.is<JsonObjectConst>()) return SUBSCRIBER_CMD_NOT_OBJECT;
  JsonObjectConst obj = doc.as<JsonObjectConst>();

  // Counted on the text, not on doc: ArduinoJson merges duplicated keys.
  unsigned found = count_value_keys(payload, len);
  if (found == 0) return SUBSCRIBER_CMD_MISSING_VALUE;
  if (found > 1) return SUBSCRIBER_CMD_DUPLICATE_VALUE;
  JsonVariantConst value = obj["value"];

  tag_value_t v;
  memset(&v, 0, sizeof(v));
  subscriber_cmd_result_t r = convert(tag->dataType, value, &v);
  if (r != SUBSCRIBER_CMD_OK) {
    set_detail(detail, detailLen, value);
    return r;
  }
  *out = v;
  return SUBSCRIBER_CMD_OK;
}

const char* subscriber_cmd_result_str(subscriber_cmd_result_t r) {
  switch (r) {
    case SUBSCRIBER_CMD_OK: return "ok";
    case SUBSCRIBER_CMD_INVALID_PARAM: return "invalid parameter";
    case SUBSCRIBER_CMD_NOT_COMMAND_TAG: return "not a command tag (topicType not SUBSCRIBE)";
    case SUBSCRIBER_CMD_NOT_WRITABLE: return "tag not writable (access not WRITE_ONLY)";
    case SUBSCRIBER_CMD_IGNORED_RETAINED: return "retained (acceptRetained false)";
    case SUBSCRIBER_CMD_TOO_LONG: return "payload too long";
    case SUBSCRIBER_CMD_INVALID_JSON: return "invalid JSON";
    case SUBSCRIBER_CMD_NOT_OBJECT: return "not a JSON object";
    case SUBSCRIBER_CMD_MISSING_VALUE: return "missing \"value\"";
    case SUBSCRIBER_CMD_DUPLICATE_VALUE: return "duplicate \"value\"";
    case SUBSCRIBER_CMD_WRONG_TYPE: return "wrong JSON type";
    case SUBSCRIBER_CMD_NOT_INTEGER: return "not an integer";
    case SUBSCRIBER_CMD_OUT_OF_RANGE: return "out of range";
    case SUBSCRIBER_CMD_UNSUPPORTED_TYPE: return "data type cannot be commanded";
    case SUBSCRIBER_CMD_NO_MEMORY: return "out of memory";
  }
  return "unknown";
}

const char* subscriber_cmd_type_name(tag_type_t t) {
  switch (t) {
    case TAG_BOOL: return "BOOL";
    case TAG_UINT16: return "UINT16";
    case TAG_INT16: return "INT16";
    case TAG_UINT32: return "UINT32";
    case TAG_INT32: return "INT32";
    case TAG_FLOAT32: return "FLOAT32";
    case TAG_STRING: return "STRING";
  }
  return "UNKNOWN";
}
