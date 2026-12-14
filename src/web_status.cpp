#include "web_status.h"

#include <stdio.h>
#include <string.h>

#include "web_config_api.h"

// ------------------------------------------------------------------ Wi-Fi

void web_status_add_wifi(JsonObject root, const web_wifi_status_t* w) {
  if (root.isNull() || w == NULL) return;

  bool gotIp = w->state == WIFI_CONNECTION_STATE_GOT_IP;
  bool associated = gotIp || w->state == WIFI_CONNECTION_STATE_CONNECTED;
  root["wifiStatus"] = gotIp;
  root["wifiStateCode"] = (int)w->state;
  root["wifiStationDisabled"] = w->stationDisabled;
  if (gotIp) {
    char ip[16];  // "255.255.255.255" + NUL
    snprintf(ip, sizeof(ip), "%u.%u.%u.%u", (unsigned)w->ip[0], (unsigned)w->ip[1],
             (unsigned)w->ip[2], (unsigned)w->ip[3]);
    root["ipAddress"] = (const char*)ip;  // const char*: copied into the document
  } else if (associated) {
    root["ipAddress"] = "Acquiring IP...";
  } else {
    root["ipAddress"] = "0.0.0.0";
  }
  if (associated) root["rssi"] = w->rssi;
}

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
  o["safeMode"] = __atomic_load_n(&bs->safeMode, __ATOMIC_RELAXED);
  o["notRunTotal"] = __atomic_load_n(&bs->notRunTotal, __ATOMIC_RELAXED);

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

// ------------------------------------------------------------------ health

uint32_t web_status_safe_mode_retry_in_s(uint64_t uptimeMs) {
  if (uptimeMs >= SYSTEM_SAFE_MODE_RETRY_MS) return 0;
  uint64_t leftMs = SYSTEM_SAFE_MODE_RETRY_MS - uptimeMs;
  return (uint32_t)((leftMs + 999ULL) / 1000ULL);
}

static void add_last_crash(JsonObject o, const system_health_crash_t* c) {
  JsonObject lc = o["lastCrash"].to<JsonObject>();
  lc["reason"] = system_reset_reason_name((system_reset_reason_t)c->resetReason);
  lc["cause"] = system_restart_cause_name((system_restart_cause_t)c->noteCause);
  char detail[SYSTEM_HEALTH_DETAIL_LEN];  // at most DETAIL_LEN - 1 chars, as documented
  web_copy_printable(detail, sizeof(detail), c->detail, sizeof(c->detail));
  lc["detail"] = (const char*)detail;  // const char*: copied into the document
  char text[SYSTEM_HEALTH_REASON_LEN];
  char described[SYSTEM_HEALTH_REASON_LEN];
  system_health_describe_crash(c, described, sizeof(described));
  web_copy_printable(text, sizeof(text), described, sizeof(described));
  lc["description"] = (const char*)text;
  lc["uptimeS"] = c->uptimeSec;
  lc["boot"] = c->bootCount;
}

void web_status_add_health(JsonObject root, const system_health_snapshot_t* h, uint64_t uptimeMs) {
  if (root.isNull() || h == NULL) return;

  JsonObject o = root["health"].to<JsonObject>();
  o["initialized"] = h->initialized;
  if (!h->initialized) return;  // nothing below is meaningful yet

  char text[SYSTEM_HEALTH_REASON_LEN];
  o["resetReason"] = system_reset_reason_name(h->resetReason);
  o["resetClass"] = system_reset_class_name(h->resetClass);
  if (h->note.valid) {
    JsonObject n = o["restartNote"].to<JsonObject>();
    n["cause"] = system_restart_cause_name(h->note.cause);
    char detail[SYSTEM_HEALTH_DETAIL_LEN];
    web_copy_printable(detail, sizeof(detail), h->note.detail, sizeof(h->note.detail));
    n["detail"] = (const char*)detail;
    n["uptimeS"] = h->note.uptimeSec;
  }

  const system_health_record_t* r = &h->record;
  o["bootCount"] = r->bootCount;
  o["crashCount"] = r->crashCount;
  o["brownoutCount"] = r->brownoutCount;
  o["crashStreak"] = r->crashStreak;
  if (r->crashCount > 0) add_last_crash(o, &r->lastCrash);

  JsonObject sm = o["safeMode"].to<JsonObject>();
  sm["active"] = h->safeMode;
  if (h->safeMode) {
    web_copy_printable(text, sizeof(text), h->safeModeReason, sizeof(h->safeModeReason));
  } else {
    text[0] = '\0';
  }
  sm["reason"] = (const char*)text;
  sm["retryInS"] = h->safeMode ? web_status_safe_mode_retry_in_s(uptimeMs) : 0u;
  // ADR 0022 / ISS-042: on built-in defaults the portal forms show defaults,
  // not the saved files; the portal warns before a save replaces them.
  sm["configDefaults"] = h->configDefaults;
  char defaultsReason[SYSTEM_HEALTH_DEFAULTS_REASON_LEN];
  defaultsReason[0] = '\0';
  if (h->configDefaults) {
    char made[SYSTEM_HEALTH_DEFAULTS_REASON_LEN];
    system_health_defaults_reason(r->crashStreak, made, sizeof(made));
    web_copy_printable(defaultsReason, sizeof(defaultsReason), made, sizeof(made));
  }
  sm["configDefaultsReason"] = (const char*)defaultsReason;  // copied into the document
  sm["streakLowered"] = h->streakLowered;

  o["stable"] = h->stableReached;
  o["storageOk"] = h->storageOk;
  if (!h->storageOk) o["storageErr"] = h->storageErr;
  o["recordReset"] = h->recordReset;
}

void web_status_add_watchdog(JsonObject root, const system_monitor_status_t* m,
                             uint32_t logDropped) {
  if (root.isNull()) return;
  if (m != NULL) {
    JsonObject o = root["watchdog"].to<JsonObject>();
    o["running"] = m->started;
    o["hwWdtOk"] = m->hwWdtOk;
    o["hwWdtTimeoutS"] = m->hwWdtTimeoutS;
    o["idle1Watched"] = m->idle1Watched;
    o["watchCount"] = m->watchCount;
    o["stackMinFreeBytes"] = m->stackMinFreeBytes;
  }
  root["logDropped"] = logDropped;
}

// ------------------------------------------- POST /api/system/normal-boot

static void write_body(char* out, size_t outSize, const char* body) {
  if (out == NULL || outSize == 0) return;
  size_t n = strlen(body);
  if (n < outSize) {
    memcpy(out, body, n + 1);
  } else {
    out[0] = '\0';
  }
}

int web_status_normal_boot_gate(bool rebootPending, bool safeMode, char* out, size_t outSize) {
  if (rebootPending) return web_config_api_reboot_gate(true, out, outSize);  // 503
  if (!safeMode) {
    write_body(out, outSize,
               "{\"status\":\"error\",\"error\":\"not in safe mode\","
               "\"message\":\"Not in safe mode: use Reboot instead\"}");
    return 409;
  }
  return 0;
}

int web_status_normal_boot_reply(bool scheduled, char* out, size_t outSize) {
  if (scheduled) {
    write_body(out, outSize,
               "{\"status\":\"ok\",\"rebooting\":true,\"message\":\"Restarting in normal mode...\"}");
    return 202;
  }
  write_body(out, outSize,
             "{\"status\":\"error\",\"rebooting\":false,"
             "\"message\":\"Reboot could not be scheduled\"}");
  return 500;
}
