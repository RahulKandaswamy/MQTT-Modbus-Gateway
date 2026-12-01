#include "web_config_api.h"

#include <stdio.h>
#include <string.h>

#include <ArduinoJson.h>

#include "config_json.h"
#include "web_status.h"  // web_copy_printable

typedef struct {
  int code;
  const char* status;  // "ok" | "error"
  const char* message;
  bool faults;         // add "faults"
  bool faultTotal;     // add "faultTotal"
  uint32_t retryAfterS;
} reply_spec_t;

static reply_spec_t spec_for(web_config_op_t op, sys_status_t status, bool rebooting) {
  switch (status) {
    case SYS_OK:
      return {200, "ok", rebooting ? "Saved. Rebooting..." : "Saved. Reboot the device to apply.",
              false, false, 0};
    case SYS_ERR_INVALID_PARAM:
      return {400, "error", "Configuration rejected", true, true, 0};
    case SYS_ERR_NO_MEMORY:
      return {503, "error", "Not enough memory, try again", false, false,
              WEB_CONFIG_API_RETRY_AFTER_S};
    case SYS_ERR_BUSY:
      return {409, "error", "Another save is in progress", false, false, 0};
    case SYS_ERR_INVALID_STATE:
      if (op == WEB_CONFIG_OP_UPLOAD) {
        return {409, "error", "Upload expired or not started", false, false, 0};
      }
      return {503, "error", "Configuration storage not ready", false, false, 0};
    case SYS_ERR_FAIL:
    default:
      return {500, "error", "Saving failed", true, false, 0};
  }
}

// Writes {"status":..,"message":..} without faults; "" if it does not fit.
static void write_short(const reply_spec_t* s, char* out, size_t outSize) {
  int n = snprintf(out, outSize, "{\"status\":\"%s\",\"message\":\"%s\"}", s->status, s->message);
  if (n < 0 || (size_t)n >= outSize) out[0] = '\0';
}

int web_config_api_reply(web_config_op_t op, sys_status_t status, const config_status_t* result,
                         bool rebooting, char* out, size_t outSize, uint32_t* retryAfterS) {
  reply_spec_t s = spec_for(op, status, rebooting);
  if (retryAfterS != NULL) *retryAfterS = s.retryAfterS;
  if (out == NULL || outSize == 0) return s.code;

  if (status == SYS_OK) {
    int n = snprintf(out, outSize, "{\"status\":\"ok\",\"message\":\"%s\",\"rebooting\":%s}",
                     s.message, rebooting ? "true" : "false");
    if (n < 0 || (size_t)n >= outSize) write_short(&s, out, outSize);
    return s.code;
  }
  if (!s.faults && !s.faultTotal) {
    write_short(&s, out, outSize);
    return s.code;
  }

  JsonDocument doc;
  doc["status"] = s.status;
  doc["message"] = s.message;
  if (s.faults) {
    JsonArray faults = doc["faults"].to<JsonArray>();
    size_t count = (result != NULL) ? result->faultCount : 0;
    if (count > CONFIG_MAX_FAULTS) count = CONFIG_MAX_FAULTS;
    char msg[CONFIG_FAULT_MSG_LEN];
    for (size_t i = 0; i < count; i++) {
      web_copy_printable(msg, sizeof(msg), result->faults[i], CONFIG_FAULT_MSG_LEN);
      faults.add((const char*)msg);  // const char*: copied into the document
    }
  }
  if (s.faultTotal) doc["faultTotal"] = (result != NULL) ? result->faultTotal : 0;

  size_t len = measureJson(doc);
  if (doc.overflowed() || len >= outSize || serializeJson(doc, out, outSize) != len) {
    write_short(&s, out, outSize);  // the code still tells what happened
  }
  return s.code;
}

int web_config_api_reboot_gate(bool rebootPending, char* out, size_t outSize) {
  if (!rebootPending) return 0;
  if (out != NULL && outSize > 0) {
    static const char kBody[] = "{\"status\":\"error\",\"message\":\"Device is rebooting\"}";
    if (sizeof(kBody) <= outSize) {
      memcpy(out, kBody, sizeof(kBody));
    } else {
      out[0] = '\0';
    }
  }
  return 503;
}

int web_config_api_too_large(uint32_t maxBytes, char* out, size_t outSize) {
  if (out != NULL && outSize > 0) {
    int n = snprintf(out, outSize,
                     "{\"status\":\"error\",\"message\":\"Too large (max %lu bytes)\"}",
                     (unsigned long)maxBytes);
    if (n < 0 || (size_t)n >= outSize) out[0] = '\0';
  }
  return 413;
}

// Copies a short error body; "" if it does not fit.
static void write_error(const char* message, char* out, size_t outSize) {
  int n = snprintf(out, outSize, "{\"status\":\"error\",\"message\":\"%s\"}", message);
  if (n < 0 || (size_t)n >= outSize) out[0] = '\0';
}

// ArduinoJson 7 writes control characters other than \b \f \n \r \t raw
// inside strings. That is not valid JSON: a browser's JSON.parse rejects it,
// and the portal could not load a configuration whose strings contain one
// (config_parse accepts them from the file). In compact output such bytes
// only occur inside strings, so each is rewritten as \u00XX, in place, from
// the end. len: serialized length (buf[len] is the NUL), cap: buffer size.
// Returns the new length, or 0 if the result does not fit (buf unchanged).
static size_t escape_control_chars(char* buf, size_t len, size_t cap) {
  size_t count = 0;
  for (size_t i = 0; i < len; i++) {
    if ((unsigned char)buf[i] < 0x20) count++;
  }
  if (count == 0) return len;
  size_t newLen = len + 5 * count;  // 1 byte becomes 6
  if (newLen >= cap) return 0;
  static const char kHex[] = "0123456789abcdef";
  buf[newLen] = '\0';
  size_t j = newLen;
  for (size_t i = len; i-- > 0;) {
    unsigned char c = (unsigned char)buf[i];
    if (c < 0x20) {
      buf[--j] = kHex[c & 0x0f];
      buf[--j] = kHex[c >> 4];
      buf[--j] = '0';
      buf[--j] = '0';
      buf[--j] = 'u';
      buf[--j] = '\\';
    } else {
      buf[--j] = (char)c;
    }
  }
  return newLen;
}

int web_config_api_get_reply(const config_system_t* cfg, ArduinoJson::Allocator* alloc, char* out,
                             size_t outSize, uint32_t* retryAfterS, sys_status_t* rc) {
  if (retryAfterS != NULL) *retryAfterS = 0;
  bool haveOut = (out != NULL && outSize > 0);

  if (cfg == NULL) {
    if (rc != NULL) *rc = SYS_ERR_INVALID_STATE;
    if (haveOut) write_error("Configuration not loaded", out, outSize);
    return 503;
  }

  // Passwords are sent as stored (ISS-017: masking needs "empty = unchanged"
  // on save first, or a portal that sends the reply back would erase them).
  JsonDocument doc = (alloc != NULL) ? JsonDocument(alloc) : JsonDocument();
  sys_status_t st = config_system_to_json(cfg, doc.to<JsonObject>());
  if (st == SYS_OK && doc.overflowed()) st = SYS_ERR_NO_MEMORY;
  if (st != SYS_OK) {
    // config_system_to_json only fails for lack of memory here (cfg and the
    // object are valid unless allocating the root object itself failed).
    if (rc != NULL) *rc = SYS_ERR_NO_MEMORY;
    if (retryAfterS != NULL) *retryAfterS = WEB_CONFIG_API_RETRY_AFTER_S;
    if (haveOut) write_error("Not enough memory, try again", out, outSize);
    return 503;
  }

  size_t len = measureJson(doc);
  if (!haveOut || len >= outSize || serializeJson(doc, out, outSize) != len ||
      escape_control_chars(out, len, outSize) == 0) {
    if (rc != NULL) *rc = SYS_ERR_FAIL;
    if (haveOut) write_error("Configuration reply too large", out, outSize);
    return 500;
  }
  if (rc != NULL) *rc = SYS_OK;
  return 200;
}

void web_config_api_set_fault(config_status_t* result, const char* msg) {
  if (result == NULL || msg == NULL) return;
  memset(result, 0, sizeof(*result));
  strncpy(result->faults[0], msg, CONFIG_FAULT_MSG_LEN - 1);
  result->faults[0][CONFIG_FAULT_MSG_LEN - 1] = '\0';
  result->faultCount = 1;
  result->faultTotal = 1;
}
