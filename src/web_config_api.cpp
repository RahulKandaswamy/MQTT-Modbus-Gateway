#include "web_config_api.h"

#include <stdio.h>
#include <string.h>

#include <ArduinoJson.h>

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

void web_config_api_set_fault(config_status_t* result, const char* msg) {
  if (result == NULL || msg == NULL) return;
  memset(result, 0, sizeof(*result));
  strncpy(result->faults[0], msg, CONFIG_FAULT_MSG_LEN - 1);
  result->faults[0][CONFIG_FAULT_MSG_LEN - 1] = '\0';
  result->faultCount = 1;
  result->faultTotal = 1;
}
