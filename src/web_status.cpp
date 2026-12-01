#include "web_status.h"

#include <string.h>

void web_copy_printable(char* dst, size_t dstSize, const char* src, size_t srcSize) {
  if (dst == NULL || dstSize == 0) return;
  size_t n = 0;
  while (src != NULL && n + 1 < dstSize && n < srcSize && src[n] != '\0') {
    unsigned char c = (unsigned char)src[n];
    dst[n] = (c >= 0x20 && c <= 0x7E) ? (char)c : '?';
    n++;
  }
  dst[n] = '\0';
}

static const char* source_name(config_source_t src) {
  return (src == CONFIG_SOURCE_FILE) ? "file" : "defaults";
}

const char* web_status_error_name(sys_status_t status) {
  switch (status) {
    case SYS_OK:                return "ok";
    case SYS_ERR_FAIL:          return "fail";
    case SYS_ERR_INVALID_PARAM: return "invalid_param";
    case SYS_ERR_INVALID_STATE: return "invalid_state";
    case SYS_ERR_NOT_FOUND:     return "not_found";
    case SYS_ERR_NO_MEMORY:     return "no_memory";
    case SYS_ERR_TIMEOUT:       return "timeout";
    case SYS_ERR_BUSY:          return "busy";
    default:                    return "unknown";
  }
}

void web_status_add_config(JsonObject root, const config_status_t* cs) {
  if (root.isNull() || cs == NULL) return;

  JsonObject o = root["config"].to<JsonObject>();
  o["ok"] = !config_has_faults(cs);
  o["fsMounted"] = cs->fsMounted;
  o["fsFormatted"] = cs->fsFormatted;
  o["system"] = source_name(cs->systemSource);
  o["tags"] = source_name(cs->tagsSource);
  o["systemFromBackup"] = cs->systemFromBackup;
  o["tagsFromBackup"] = cs->tagsFromBackup;
  o["tagsLoaded"] = cs->tagsLoaded;
  o["tagsSkipped"] = cs->tagsSkipped;
  o["faultTotal"] = cs->faultTotal;

  JsonArray faults = o["faults"].to<JsonArray>();
  size_t count = cs->faultCount;
  if (count > CONFIG_MAX_FAULTS) count = CONFIG_MAX_FAULTS;
  char msg[CONFIG_FAULT_MSG_LEN];
  for (size_t i = 0; i < count; i++) {
    web_copy_printable(msg, sizeof(msg), cs->faults[i], CONFIG_FAULT_MSG_LEN);
    faults.add((const char*)msg);  // const char*: copied into the document
  }
}

void web_status_add_boot(JsonObject root, const system_boot_status_t* bs, bool complete) {
  if (root.isNull() || bs == NULL) return;

  // Acquire load first: entries below this count are fully written.
  size_t count = __atomic_load_n(&bs->faultCount, __ATOMIC_ACQUIRE);
  if (count > SYSTEM_MAX_BOOT_FAULTS) count = SYSTEM_MAX_BOOT_FAULTS;

  JsonObject o = root["boot"].to<JsonObject>();
  o["complete"] = complete;
  o["degraded"] = __atomic_load_n(&bs->degraded, __ATOMIC_RELAXED);
  o["recoveryFailed"] = __atomic_load_n(&bs->recoveryFailed, __ATOMIC_RELAXED);
  o["faultTotal"] = __atomic_load_n(&bs->faultTotal, __ATOMIC_RELAXED);

  JsonArray faults = o["faults"].to<JsonArray>();
  char step[SYSTEM_BOOT_STEP_NAME_LEN];
  for (size_t i = 0; i < count; i++) {
    const system_boot_fault_t* f = &bs->faults[i];
    JsonObject e = faults.add<JsonObject>();
    web_copy_printable(step, sizeof(step), f->step, SYSTEM_BOOT_STEP_NAME_LEN);
    e["step"] = (const char*)step;  // const char*: copied into the document
    e["status"] = (int)f->status;
    e["skipped"] = f->skipped;
    e["error"] = web_status_error_name(f->status);
  }
}
