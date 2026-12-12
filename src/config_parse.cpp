// Host-testable parsing, defaults and validation of the gateway config files.
// No Arduino / LittleFS / FreeRTOS includes here (see config_parse.h).

#include "config_parse.h"

#include <ArduinoJson.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ============================================================ JSON memory */

namespace {

// malloc-backed ArduinoJson allocator used by EVERY parse. It records whether
// an allocation really failed: ArduinoJson 7 also returns NoMemory for
// content it can never hold, without any allocation failing (a string longer
// than 65535 chars; on ESP32, more than 65535 slots in one document). Only
// NoMemory together with failed() is a memory shortage; NoMemory alone is a
// content fault.
//
// It can also cap the bytes a document uses (config_set_parse_memory_limit,
// host tests). Only then does each block carry a size header so
// reallocate/deallocate can keep the running total; with limit 0
// (production) blocks are plain malloc() blocks and the only overhead is the
// NULL check. The header mode is chosen when no block is outstanding, so a
// limit change never mixes the two kinds of block.
// State is ONE global shared by every document and is not protected: not
// thread-safe, one parse at a time (config_store / config_service serialize).
class LimitedAllocator : public ArduinoJson::Allocator {
 public:
  void setLimit(size_t limit) { limit_ = limit; }
  void resetFailed() { failed_ = false; }
  bool failed() const { return failed_; }

  void* allocate(size_t size) override {
    if (outstanding_ == 0) headers_ = (limit_ != 0);
    void* p = headers_ ? allocate_counted(size) : malloc(size);
    if (p == NULL) {
      failed_ = true;
      return NULL;
    }
    outstanding_++;
    return p;
  }

  void deallocate(void* ptr) override {
    if (ptr == NULL) return;
    if (headers_) {
      Header* h = (Header*)ptr - 1;
      used_ -= h->size;
      free(h);
    } else {
      free(ptr);
    }
    outstanding_--;
  }

  void* reallocate(void* ptr, size_t newSize) override {
    if (ptr == NULL) return allocate(newSize);
    void* p = headers_ ? reallocate_counted(ptr, newSize) : realloc(ptr, newSize);
    if (p == NULL) failed_ = true;  // old block still valid
    return p;
  }

 private:
  union Header {
    size_t size;
    max_align_t align;  // keeps the payload suitably aligned
  };

  void* allocate_counted(size_t size) {
    if (limit_ != 0 && (size > limit_ || used_ > limit_ - size)) return NULL;
    Header* h = (Header*)malloc(sizeof(Header) + size);
    if (h == NULL) return NULL;
    h->size = size;
    used_ += size;
    return h + 1;
  }

  void* reallocate_counted(void* ptr, size_t newSize) {
    Header* h = (Header*)ptr - 1;
    size_t oldSize = h->size;
    if (limit_ != 0 && newSize > oldSize) {
      size_t grow = newSize - oldSize;
      if (grow > limit_ || used_ > limit_ - grow) return NULL;
    }
    Header* nh = (Header*)realloc(h, sizeof(Header) + newSize);
    if (nh == NULL) return NULL;
    nh->size = newSize;
    used_ = used_ - oldSize + newSize;
    return nh + 1;
  }

  size_t limit_ = 0;
  size_t used_ = 0;
  size_t outstanding_ = 0;
  bool headers_ = false;
  bool failed_ = false;
};

LimitedAllocator gJsonAllocator;

}  // namespace

void config_set_parse_memory_limit(size_t maxBytes) { gJsonAllocator.setLimit(maxBytes); }

// Reason for DeserializationError::NoMemory: a real allocation failure is a
// memory shortage (status->noMemory); otherwise the content is too big for
// ArduinoJson (string > 65535 chars, too many values) and can never parse.
// Both short enough for the fallback messages (<= 28 chars).
static const char* no_memory_reason(config_status_t* st) {
  if (gJsonAllocator.failed()) {
    st->noMemory = true;
    return "not enough memory to parse";
  }
  return "string or document too big";
}

/* ================================================================== status */

static config_fault_hook_t gFaultHook = NULL;

config_file_size_t config_check_file_size(size_t size, size_t limit) {
  if (size == 0) return CONFIG_FILE_SIZE_EMPTY;
  if (size > limit) return CONFIG_FILE_SIZE_TOO_LARGE;
  return CONFIG_FILE_SIZE_OK;
}

void config_set_fault_hook(config_fault_hook_t hook) { gFaultHook = hook; }

config_fault_hook_t config_get_fault_hook(void) { return gFaultHook; }

void config_status_reset(config_status_t* s) {
  if (s == NULL) return;
  memset(s, 0, sizeof(*s));
  s->fsMounted = false;
  s->fsFormatted = false;
  s->systemSource = CONFIG_SOURCE_FILE;
  s->tagsSource = CONFIG_SOURCE_FILE;
}

bool config_fault_is_file_level(const char* msg) {
  if (msg == NULL) return false;
  return strncmp(msg, "system_config.json:", 19) == 0 ||
         strncmp(msg, "tag_config.json:", 16) == 0 || strncmp(msg, "LittleFS", 8) == 0;
}

static void format_fault(char* msg, const char* fmt, va_list ap) {
  int n = vsnprintf(msg, CONFIG_FAULT_MSG_LEN, fmt, ap);
  if (n < 0) strncpy(msg, "config fault (unformattable)", CONFIG_FAULT_MSG_LEN - 1);
  msg[CONFIG_FAULT_MSG_LEN - 1] = '\0';
}

static void append_fault(config_status_t* s, const char* msg) {
  memcpy(s->faults[s->faultCount], msg, CONFIG_FAULT_MSG_LEN);
  s->faultCount++;
}

void config_status_add_fault(config_status_t* s, const char* fmt, ...) {
  if (s == NULL || fmt == NULL) return;

  char msg[CONFIG_FAULT_MSG_LEN];
  va_list ap;
  va_start(ap, fmt);
  format_fault(msg, fmt, ap);
  va_end(ap);

  if (s->faultTotal < UINT16_MAX) s->faultTotal++;

  // Only stored faults reach the hook: logging stays bounded (USB-CDC writes
  // can block when no host reads, and this runs before the portal starts).
  if (s->faultCount < CONFIG_MAX_FAULTS) {
    append_fault(s, msg);
    if (gFaultHook != NULL) gFaultHook(msg);
  }
}

void config_status_add_file_fault(config_status_t* s, const char* fmt, ...) {
  if (s == NULL || fmt == NULL) return;

  char msg[CONFIG_FAULT_MSG_LEN];
  va_list ap;
  va_start(ap, fmt);
  format_fault(msg, fmt, ap);
  va_end(ap);

  if (s->faultTotal < UINT16_MAX) s->faultTotal++;

  if (s->faultCount >= CONFIG_MAX_FAULTS) {
    // Full: drop the newest field/tag fault (it was already logged) so the
    // file-level fault is kept; order of the remaining entries is preserved.
    for (int i = (int)s->faultCount - 1; i >= 0; i--) {
      if (!config_fault_is_file_level(s->faults[i])) {
        for (int j = i; j + 1 < (int)s->faultCount; j++) {
          memcpy(s->faults[j], s->faults[j + 1], CONFIG_FAULT_MSG_LEN);
        }
        s->faultCount--;
        break;
      }
    }
  }
  // Only a run with more than CONFIG_MAX_FAULTS file-level faults (not
  // possible today: mount/format faults, two per file (main + backup) and
  // the registry stay below the cap) leaves it unstored; it is still logged.
  if (s->faultCount < CONFIG_MAX_FAULTS) append_fault(s, msg);
  if (gFaultHook != NULL) gFaultHook(msg);
}

bool config_has_faults(const config_status_t* s) {
  if (s == NULL) return false;
  return s->faultTotal > 0 || s->fsFormatted || s->systemSource == CONFIG_SOURCE_DEFAULTS ||
         s->tagsSource == CONFIG_SOURCE_DEFAULTS;
}

/* ============================================================ system config */

static void copy_str(char* dst, size_t cap, const char* src) {
  strncpy(dst, src, cap - 1);
  dst[cap - 1] = '\0';
}

// Default portal login: the documented recovery login (README). Also used
// when a file has empty credentials (reset_empty_portal_credentials).
static const char kDefaultPortalUsername[] = "admin";
static const char kDefaultPortalPassword[] = "admin";

void config_system_defaults(config_system_t* out) {
  if (out == NULL) return;
  memset(out, 0, sizeof(*out));

  copy_str(out->wifi.ssid, sizeof(out->wifi.ssid), "abcd");
  // "" = open network (ISS-044). The old placeholder "1234" could never work
  // (WPA2 needs 8..63 characters) and would fail a strict save of the
  // running defaults (GET /api/config -> POST /api/config).
  copy_str(out->wifi.password, sizeof(out->wifi.password), "");
  out->wifi.autoReconnect = true;
  out->wifi.reconnectTimeoutMs = 20000;

  copy_str(out->mqtt.broker, sizeof(out->mqtt.broker), "www.abcd.com");
  out->mqtt.port = 1883;
  copy_str(out->mqtt.username, sizeof(out->mqtt.username), "abcd");
  copy_str(out->mqtt.password, sizeof(out->mqtt.password), "1234");
  copy_str(out->mqtt.clientId, sizeof(out->mqtt.clientId), "abcd");
  out->mqtt.secure = false;
  // Ignored for the connection (always a clean session, ADR 0019); true so the
  // defaults match what the gateway does and mqtt_init does not warn.
  out->mqtt.cleanSession = true;
  out->mqtt.autoReconnect = true;
  out->mqtt.keepAlive = 120;

  out->modbus.baudrate = 9600;
  out->modbus.serialConfig = CONFIG_SERIAL_8N1;
  out->modbus.txPin = 17;
  out->modbus.rxPin = 18;
  out->modbus.timeoutMs = 2000;

  out->scanIntervalMs = 10000;
  out->publishIntervalMs = 20000;

  copy_str(out->portalUsername, sizeof(out->portalUsername), kDefaultPortalUsername);
  copy_str(out->portalPassword, sizeof(out->portalPassword), kDefaultPortalPassword);
}

// ISS-030: PsychicHttp's AuthenticationMiddleware skips authentication when
// the username or the password is "", which would open the whole portal. Such
// a pair is never handed out: BOTH fall back to the defaults (a mixed pair,
// the user's name with the default password, is a login nobody knows).
// Only "" counts; whitespace is a weak but working credential.
// reportFault false on the save path: kSaveRequired already rejected each
// empty field there, with its own fault.
static void reset_empty_portal_credentials(config_system_t* out, bool reportFault,
                                           config_status_t* st) {
  bool userEmpty = out->portalUsername[0] == '\0';
  bool passEmpty = out->portalPassword[0] == '\0';
  if (!userEmpty && !passEmpty) return;

  copy_str(out->portalUsername, sizeof(out->portalUsername), kDefaultPortalUsername);
  copy_str(out->portalPassword, sizeof(out->portalPassword), kDefaultPortalPassword);
  if (!reportFault) return;
  // Field names only, never values.
  if (userEmpty && passEmpty) {
    config_status_add_fault(st, "system: portal credentials empty, defaults used");
  } else {
    config_status_add_fault(st, "system: %s empty, defaults used",
                            userEmpty ? "portal.username" : "portal.password");
  }
}

// Field readers: a missing (null) field keeps the default silently; a present
// but invalid field keeps the default and records a fault. Fault messages
// name the field only, never its value (no secrets in logs).

static void read_bool(JsonObjectConst obj, const char* key, const char* path,
                      bool* dst, config_status_t* st) {
  JsonVariantConst v = obj[key];
  if (v.isNull()) return;
  if (!v.is<bool>()) {
    config_status_add_fault(st, "system: %s wrong type, default used", path);
    return;
  }
  *dst = v.as<bool>();
}

static bool read_uint(JsonObjectConst obj, const char* key, const char* path,
                      uint32_t minV, uint32_t maxV, uint32_t* dst,
                      config_status_t* st) {
  JsonVariantConst v = obj[key];
  if (v.isNull()) return false;
  if (v.is<bool>() || !v.is<double>()) {
    config_status_add_fault(st, "system: %s wrong type, default used", path);
    return false;
  }
  if (!v.is<uint32_t>()) {  // negative, fractional or > UINT32_MAX
    config_status_add_fault(st, "system: %s out of range, default used", path);
    return false;
  }
  uint32_t x = v.as<uint32_t>();
  if (x < minV || x > maxV) {
    config_status_add_fault(st, "system: %s out of range, default used", path);
    return false;
  }
  *dst = x;
  return true;
}

static void read_u32(JsonObjectConst obj, const char* key, const char* path,
                     uint32_t minV, uint32_t maxV, uint32_t* dst,
                     config_status_t* st) {
  uint32_t x = 0;
  if (read_uint(obj, key, path, minV, maxV, &x, st)) *dst = x;
}

static void read_u16(JsonObjectConst obj, const char* key, const char* path,
                     uint16_t minV, uint16_t maxV, uint16_t* dst,
                     config_status_t* st) {
  uint32_t x = 0;
  if (read_uint(obj, key, path, minV, maxV, &x, st)) *dst = (uint16_t)x;
}

static void read_u8(JsonObjectConst obj, const char* key, const char* path,
                    uint8_t minV, uint8_t maxV, uint8_t* dst,
                    config_status_t* st) {
  uint32_t x = 0;
  if (read_uint(obj, key, path, minV, maxV, &x, st)) *dst = (uint8_t)x;
}

// Returns true if *dst now holds the file's value ("" included); false if the
// key is missing or invalid (*dst keeps the default).
static bool read_str(JsonObjectConst obj, const char* key, const char* path,
                     char* dst, size_t cap, config_status_t* st) {
  JsonVariantConst v = obj[key];
  if (v.isNull()) return false;
  if (!v.is<const char*>()) {
    config_status_add_fault(st, "system: %s wrong type, default used", path);
    return false;
  }
  const char* s = v.as<const char*>();
  if (s == NULL || strlen(s) >= cap) {
    config_status_add_fault(st, "system: %s too long, default used", path);
    return false;
  }
  copy_str(dst, cap, s);
  return true;
}

// ISS-044: an explicit "wifi.ssid": "" is kept (the Wi-Fi service then leaves
// the station off; hotspot and portal stay up) and reported, so the portal
// shows why the gateway never joins a network. A MISSING ssid key keeps the
// default "abcd" without a fault, as before (ISS-003 tracks missing fields).
// reportFault false on the save path: kSaveRequired already rejects "" there
// with "system: wifi.ssid empty". This fault is boot-only, so it never reaches
// a save rejection and needs no outcome suffix (config_store strip_outcome).
static void check_wifi_ssid(const config_system_t* out, bool readFromFile, bool reportFault,
                            config_status_t* st) {
  if (!readFromFile || !reportFault || out->wifi.ssid[0] != '\0') return;
  config_status_add_fault(st, "system: wifi.ssid empty: Wi-Fi station off, hotspot only");
}

// WPA2: a passphrase has 8..63 characters, 64 is a hex PSK; WiFi.begin()
// fails at every retry with 1..7 (Arduino-ESP32 2.0.17). "" = open network.
// Lengths above 64 do not fit the buffer and are already "too long" in
// read_str. Counted in bytes, as the driver does.
static const size_t kWifiMinPasswordLen = 8;

// ISS-044: a password of 1..7 characters is kept (the default "" would turn a
// WPA2 network into a failing open-network attempt; neither connects) and
// reported; on the save path the same fault rejects the save. The text states
// no outcome, so it reads correctly in both places. The default "" passes.
static void check_wifi_password(const config_system_t* out, config_status_t* st) {
  size_t n = strlen(out->wifi.password);
  if (n == 0 || n >= kWifiMinPasswordLen) return;
  config_status_add_fault(st, "system: wifi.password must be empty (open) or 8-64 characters");
}

// Shortest Wi-Fi retry delay (wifi.reconnectTimeoutMs). The Wi-Fi task checks
// the retry deadline right after each event and after every 1 s receive, so
// a few milliseconds mean a new WiFi.begin() almost at once after every
// failure (an immediate begin failure can loop with only the log lines in
// between), hammering the access point and the log. Below 1 s gains nothing
// over the task's 1 s deadline resolution. Smaller values get the default
// with "out of range" (boot) or reject the save.
static const uint32_t kWifiMinReconnectMs = 1000;

static void read_serial(JsonObjectConst obj, const char* key, const char* path,
                        config_serial_mode_t* dst, config_status_t* st) {
  JsonVariantConst v = obj[key];
  if (v.isNull()) return;
  const char* s = v.is<const char*>() ? v.as<const char*>() : NULL;
  if (s != NULL && strcmp(s, "SERIAL_8N1") == 0) { *dst = CONFIG_SERIAL_8N1; return; }
  if (s != NULL && strcmp(s, "SERIAL_8E1") == 0) { *dst = CONFIG_SERIAL_8E1; return; }
  if (s != NULL && strcmp(s, "SERIAL_8O1") == 0) { *dst = CONFIG_SERIAL_8O1; return; }
  if (s != NULL && strcmp(s, "SERIAL_8N2") == 0) { *dst = CONFIG_SERIAL_8N2; return; }
  config_status_add_fault(st, "system: %s unknown value, default used", path);
}

// Returns the section object, or a null object if the section is missing or
// not an object (fault recorded for the latter). Reading keys from a null
// object yields null variants, so all fields keep their defaults.
static JsonObjectConst section(JsonObjectConst root, const char* key,
                               config_status_t* st) {
  JsonVariantConst v = root[key];
  if (!v.isNull() && !v.is<JsonObjectConst>()) {
    config_status_add_fault(st, "system: %s not an object, defaults used", key);
    return JsonObjectConst();
  }
  return v.as<JsonObjectConst>();
}

void config_system_fallback(config_system_t* out, config_status_t* st,
                            const char* reason) {
  if (out != NULL) config_system_defaults(out);
  if (st == NULL) return;
  st->systemSource = CONFIG_SOURCE_DEFAULTS;
  config_status_add_file_fault(st, "system_config.json: %s, defaults used",
                               reason != NULL ? reason : "unusable");
}

// Sections a saved system_config.json must contain (config_parse_system_for_save).
static const char* const kSystemSections[] = {"wifi",        "mqtt",      "modbus",
                                              "acquisition", "publisher", "portal"};

// Fields a saved file must set (config_parse_system_for_save). Their defaults
// do not work on a real site; empty portal credentials would even disable
// authentication (ISS-030).
typedef struct {
  const char* section;
  const char* key;
  const char* path;
  bool nonEmptyString;  // also reject ""
} save_required_t;

static const save_required_t kSaveRequired[] = {
    {"wifi", "ssid", "wifi.ssid", true},
    {"mqtt", "broker", "mqtt.broker", true},
    {"mqtt", "port", "mqtt.port", false},
    // The portal entries MUST stay nonEmptyString = true: on the save path
    // reset_empty_portal_credentials (reportFault = false) replaces "" with
    // admin/admin without a fault and relies on these entries to reject the
    // save. Without them an empty credential would be saved as admin/admin.
    {"portal", "username", "portal.username", true},
    {"portal", "password", "portal.password", true},
};

// text/len non-empty, out/st non-NULL (checked by the callers).
static sys_status_t parse_system_doc(JsonDocument& doc, const char* text, size_t len,
                                     bool requireSections, config_system_t* out,
                                     config_status_t* st) {
  gJsonAllocator.resetFailed();
  DeserializationError err = deserializeJson(doc, text, len);
  if (err == DeserializationError::NoMemory) {
    config_system_fallback(out, st, no_memory_reason(st));
    return SYS_OK;
  }
  if (err) {
    char reason[40];
    snprintf(reason, sizeof(reason), "bad JSON (%s)", err.c_str());
    config_system_fallback(out, st, reason);
    return SYS_OK;
  }
  if (!doc.is<JsonObjectConst>()) {
    config_system_fallback(out, st, "root not an object");
    return SYS_OK;
  }

  config_system_defaults(out);

  st->systemSource = CONFIG_SOURCE_FILE;
  JsonObjectConst root = doc.as<JsonObjectConst>();

  if (requireSections) {
    for (size_t i = 0; i < sizeof(kSystemSections) / sizeof(kSystemSections[0]); i++) {
      if (root[kSystemSections[i]].isNull()) {
        config_status_add_fault(st, "system: missing section %s", kSystemSections[i]);
      }
    }
    // Fields whose default is unusable in the field. A missing section is
    // already reported above; wrong types are reported by the readers below.
    for (size_t i = 0; i < sizeof(kSaveRequired) / sizeof(kSaveRequired[0]); i++) {
      const save_required_t* r = &kSaveRequired[i];
      JsonVariantConst sec = root[r->section];
      if (!sec.is<JsonObjectConst>()) continue;
      JsonVariantConst v = sec[r->key];
      if (v.isNull()) {
        config_status_add_fault(st, "system: missing %s", r->path);
      } else if (r->nonEmptyString && v.is<const char*>()) {
        const char* s = v.as<const char*>();
        if (s == NULL || s[0] == '\0') config_status_add_fault(st, "system: %s empty", r->path);
      }
    }
  }

  JsonObjectConst wifi = section(root, "wifi", st);
  bool ssidRead =
      read_str(wifi, "ssid", "wifi.ssid", out->wifi.ssid, sizeof(out->wifi.ssid), st);
  check_wifi_ssid(out, ssidRead, !requireSections, st);
  read_str(wifi, "password", "wifi.password", out->wifi.password, sizeof(out->wifi.password),
           st);
  check_wifi_password(out, st);
  read_bool(wifi, "autoReconnect", "wifi.autoReconnect", &out->wifi.autoReconnect, st);
  read_u32(wifi, "reconnectTimeoutMs", "wifi.reconnectTimeoutMs", kWifiMinReconnectMs,
           UINT32_MAX, &out->wifi.reconnectTimeoutMs, st);

  JsonObjectConst mqtt = section(root, "mqtt", st);
  read_str(mqtt, "broker", "mqtt.broker", out->mqtt.broker, sizeof(out->mqtt.broker), st);
  read_u16(mqtt, "port", "mqtt.port", 1, 65535, &out->mqtt.port, st);
  read_str(mqtt, "username", "mqtt.username", out->mqtt.username,
           sizeof(out->mqtt.username), st);
  read_str(mqtt, "password", "mqtt.password", out->mqtt.password,
           sizeof(out->mqtt.password), st);
  read_str(mqtt, "clientId", "mqtt.clientId", out->mqtt.clientId,
           sizeof(out->mqtt.clientId), st);
  read_bool(mqtt, "secure", "mqtt.secure", &out->mqtt.secure, st);
  read_bool(mqtt, "cleanSession", "mqtt.cleanSession", &out->mqtt.cleanSession, st);
  read_bool(mqtt, "autoReconnect", "mqtt.autoReconnect", &out->mqtt.autoReconnect, st);
  read_u16(mqtt, "keepAlive", "mqtt.keepAlive", 0, 65535, &out->mqtt.keepAlive, st);

  JsonObjectConst mb = section(root, "modbus", st);
  read_u32(mb, "baudrate", "modbus.baudrate", 1, UINT32_MAX, &out->modbus.baudrate, st);
  read_serial(mb, "serialConfig", "modbus.serialConfig", &out->modbus.serialConfig, st);
  read_u8(mb, "txPin", "modbus.txPin", 0, 255, &out->modbus.txPin, st);
  read_u8(mb, "rxPin", "modbus.rxPin", 0, 255, &out->modbus.rxPin, st);
  read_u16(mb, "timeoutMs", "modbus.timeoutMs", 1, 65535, &out->modbus.timeoutMs, st);

  JsonObjectConst acq = section(root, "acquisition", st);
  read_u32(acq, "scanIntervalMs", "acquisition.scanIntervalMs", 1, UINT32_MAX,
           &out->scanIntervalMs, st);

  JsonObjectConst pub = section(root, "publisher", st);
  read_u32(pub, "publishIntervalMs", "publisher.publishIntervalMs", 1, UINT32_MAX,
           &out->publishIntervalMs, st);

  JsonObjectConst portal = section(root, "portal", st);
  read_str(portal, "username", "portal.username", out->portalUsername,
           sizeof(out->portalUsername), st);
  read_str(portal, "password", "portal.password", out->portalPassword,
           sizeof(out->portalPassword), st);
  reset_empty_portal_credentials(out, !requireSections, st);

  return SYS_OK;
}

static sys_status_t parse_system(const char* text, size_t len, bool requireSections,
                                 config_system_t* out, config_status_t* st) {
  if (out == NULL || st == NULL) return SYS_ERR_INVALID_PARAM;

  if (text == NULL || len == 0) {
    config_system_fallback(out, st, "missing or empty");
    return SYS_OK;
  }

  // Always through gJsonAllocator: it tells real allocation failures apart.
  JsonDocument doc(&gJsonAllocator);
  return parse_system_doc(doc, text, len, requireSections, out, st);
}

sys_status_t config_parse_system(const char* text, size_t len,
                                 config_system_t* out, config_status_t* st) {
  return parse_system(text, len, false, out, st);
}

sys_status_t config_parse_system_for_save(const char* text, size_t len,
                                          config_system_t* out, config_status_t* st) {
  return parse_system(text, len, true, out, st);
}

/* =============================================================== tag config */

static char* dup_str(const char* s) {
  if (s == NULL) s = "";
  size_t n = strlen(s) + 1;
  char* p = (char*)malloc(n);
  if (p != NULL) memcpy(p, s, n);
  return p;
}

static void free_tag_strings(tag_config_t* t) {
  free((void*)t->name);
  free((void*)t->unit);
  free((void*)t->topic);
  t->name = NULL;
  t->unit = NULL;
  t->topic = NULL;
}

void config_tag_list_free(config_tag_list_t* list) {
  if (list == NULL) return;
  if (list->tags != NULL) {
    for (uint16_t i = 0; i < list->count; i++) free_tag_strings(&list->tags[i]);
    free(list->tags);
  }
  list->tags = NULL;
  list->count = 0;
}

// String fields: NULL = missing / not a string.
static const char* str_or_null(JsonVariantConst v) {
  return v.is<const char*>() ? v.as<const char*>() : NULL;
}

static bool parse_data_type(const char* s, tag_type_t* out) {
  static const struct { const char* name; tag_type_t type; } kTypes[] = {
      {"TAG_BOOL", TAG_BOOL},       {"TAG_UINT16", TAG_UINT16},
      {"TAG_INT16", TAG_INT16},     {"TAG_UINT32", TAG_UINT32},
      {"TAG_INT32", TAG_INT32},     {"TAG_FLOAT32", TAG_FLOAT32},
      {"TAG_STRING", TAG_STRING},
  };
  if (s == NULL) return false;
  for (size_t i = 0; i < sizeof(kTypes) / sizeof(kTypes[0]); i++) {
    if (strcmp(s, kTypes[i].name) == 0) {
      *out = kTypes[i].type;
      return true;
    }
  }
  return false;
}

// Register count used when "quantity" is omitted (backward compatibility).
static uint32_t default_quantity(tag_type_t type) {
  switch (type) {
    case TAG_UINT32:
    case TAG_INT32:
    case TAG_FLOAT32:
      return 2;
    case TAG_BOOL:
    case TAG_UINT16:
    case TAG_INT16:
    case TAG_STRING:
      return 1;
  }
  return 1;
}

static bool quantity_matches(tag_type_t type, uint32_t q) {
  switch (type) {
    case TAG_BOOL:
    case TAG_UINT16:
    case TAG_INT16:
      return q == 1;
    case TAG_UINT32:
    case TAG_INT32:
    case TAG_FLOAT32:
      return q == 2;
    case TAG_STRING:
      return q >= 1;
  }
  return false;
}

// Enum readers: missing keeps the default silently; present but unknown sets
// *unknown so the caller can warn (only for tags that are kept).
static tag_topic_type_t parse_topic_type(JsonVariantConst v, bool* unknown) {
  if (v.isNull()) return TAG_TOPIC_TYPE_PUBLISH;
  const char* s = str_or_null(v);
  if (s != NULL && strcmp(s, "SUBSCRIBE") == 0) return TAG_TOPIC_TYPE_SUBSCRIBE;
  if (s != NULL && strcmp(s, "PUBLISH") == 0) return TAG_TOPIC_TYPE_PUBLISH;
  *unknown = true;
  return TAG_TOPIC_TYPE_PUBLISH;
}

static tag_source_t parse_source(JsonVariantConst v, bool* unknown) {
  if (v.isNull()) return TAG_SOURCE_MODBUS;
  const char* s = str_or_null(v);
  if (s != NULL && strcmp(s, "MODBUS") == 0) return TAG_SOURCE_MODBUS;
  if (s != NULL && strcmp(s, "CAN") == 0) return TAG_SOURCE_CAN;
  if (s != NULL && strcmp(s, "SYSTEM") == 0) return TAG_SOURCE_SYSTEM;
  *unknown = true;
  return TAG_SOURCE_MODBUS;
}

static tag_access_t parse_access(JsonVariantConst v, bool* unknown) {
  if (v.isNull()) return TAG_ACCESS_READ_ONLY;
  const char* s = str_or_null(v);
  if (s != NULL && strcmp(s, "READ_ONLY") == 0) return TAG_ACCESS_READ_ONLY;
  if (s != NULL && strcmp(s, "WRITE_ONLY") == 0) return TAG_ACCESS_WRITE_ONLY;
  if (s != NULL && strcmp(s, "READ_WRITE") == 0) return TAG_ACCESS_READ_WRITE;
  *unknown = true;
  return TAG_ACCESS_READ_ONLY;
}

static word_order_t parse_word_order(JsonVariantConst v, bool* unknown) {
  if (v.isNull()) return WORD_CDAB;
  const char* s = str_or_null(v);
  if (s != NULL && strcmp(s, "WORD_ABCD") == 0) return WORD_ABCD;
  if (s != NULL && strcmp(s, "WORD_CDAB") == 0) return WORD_CDAB;
  if (s != NULL && strcmp(s, "WORD_BADC") == 0) return WORD_BADC;
  if (s != NULL && strcmp(s, "WORD_DCBA") == 0) return WORD_DCBA;
  *unknown = true;
  return WORD_CDAB;
}

// Optional unsigned integer: missing -> def; present -> must be an integer in
// [minV, maxV]. Returns false if present and invalid.
static bool opt_uint(JsonVariantConst v, uint32_t def, uint32_t minV,
                     uint32_t maxV, uint32_t* out) {
  if (v.isNull()) {
    *out = def;
    return true;
  }
  if (v.is<bool>() || !v.is<uint32_t>()) return false;
  uint32_t x = v.as<uint32_t>();
  if (x < minV || x > maxV) return false;
  *out = x;
  return true;
}

typedef enum { TAG_PARSE_OK, TAG_PARSE_SKIP, TAG_PARSE_NO_MEMORY } tag_parse_result_t;

// 32-bit FNV-1a of a topic. Only a pre-filter for the duplicate-topic check:
// equal hashes are confirmed with strcmp, so a collision costs one strcmp and
// never skips a tag wrongly.
static uint32_t topic_hash(const char* s) {
  uint32_t h = 2166136261u;
  for (; *s != '\0'; s++) {
    h ^= (uint8_t)*s;
    h *= 16777619u;
  }
  return h;
}

// Parses one array entry into *tag. On TAG_PARSE_SKIP one fault has been
// recorded; on TAG_PARSE_OK *tag owns three malloc'd strings and
// acceptedHashes[acceptedCount] holds topic_hash(tag->topic).
// acceptedHashes[i] is topic_hash(accepted[i].topic) for i < acceptedCount.
static tag_parse_result_t parse_one_tag(JsonVariantConst v, size_t index,
                                        const tag_config_t* accepted,
                                        uint32_t* acceptedHashes,
                                        uint16_t acceptedCount,
                                        tag_config_t* tag, config_status_t* st) {
  memset(tag, 0, sizeof(*tag));

  char label[24];
  JsonVariantConst idV = v["tagId"];
  bool idValid = !idV.is<bool>() && idV.is<uint32_t>();
  // Top bit reserved for the Modbus write token (TAG_ID_MAX, ISS-009). The
  // id is not usable, so the tag is labelled by its index like other
  // invalid ids.
  bool idTooLarge = idValid && idV.as<uint32_t>() > TAG_ID_MAX;
  if (idTooLarge) idValid = false;
  if (idValid) {
    tag->tagId = idV.as<uint32_t>();
    snprintf(label, sizeof(label), "tag %lu", (unsigned long)tag->tagId);
  } else {
    snprintf(label, sizeof(label), "tag[%lu]", (unsigned long)index);
  }

#define SKIP(reason)                                                  \
  do {                                                                \
    config_status_add_fault(st, "%s: %s, skipped", label, reason);    \
    return TAG_PARSE_SKIP;                                            \
  } while (0)

  if (!v.is<JsonObjectConst>()) SKIP("not an object");
  if (idV.isNull()) SKIP("missing tagId");
  if (idTooLarge) SKIP("tagId above 2147483647");
  if (!idValid) SKIP("invalid tagId");

  JsonVariantConst dtV = v["dataType"];
  if (dtV.isNull()) SKIP("missing dataType");
  if (!parse_data_type(str_or_null(dtV), &tag->dataType)) SKIP("unknown dataType");

  bool unknownSource = false, unknownTopicType = false, unknownAccess = false,
       unknownWordOrder = false;
  tag->source = parse_source(v["source"], &unknownSource);
  tag->topicType = parse_topic_type(v["topicType"], &unknownTopicType);
  tag->access = parse_access(v["access"], &unknownAccess);

  if (tag->source == TAG_SOURCE_MODBUS) {
    JsonVariantConst mbV = v["modbus"];
    if (!mbV.is<JsonObjectConst>()) SKIP("MODBUS source without modbus object");
    JsonObjectConst mb = mbV.as<JsonObjectConst>();
    uint32_t slave = 0, addr = 0, qty = 0, fc = 0;
    if (!opt_uint(mb["slaveId"], 1, 1, 247, &slave)) SKIP("slaveId not in 1..247");
    if (!opt_uint(mb["address"], 0, 0, 65535, &addr)) SKIP("invalid address");
    if (!opt_uint(mb["quantity"], default_quantity(tag->dataType), 0, 65535, &qty) ||
        !quantity_matches(tag->dataType, qty))
      SKIP("quantity does not match dataType");
    if (!opt_uint(mb["functionCode"], 3, 0, 255, &fc)) SKIP("invalid functionCode");
    tag->sourceConfig.modbus.slaveId = (uint8_t)slave;
    tag->sourceConfig.modbus.address = (uint16_t)addr;
    tag->sourceConfig.modbus.quantity = (uint16_t)qty;
    tag->sourceConfig.modbus.functionCode = (uint8_t)fc;
    tag->sourceConfig.modbus.wordOrder = parse_word_order(mb["wordOrder"], &unknownWordOrder);
  }

  // Safety-relevant (ADR 0019): a wrong type is not guessed, the tag is
  // skipped like other wrong-typed tag fields. null = absent. Accepted on
  // tags that cannot receive commands (no effect there, no fault), like the
  // modbus fields of a non-MODBUS tag.
  JsonVariantConst arV = v["acceptRetained"];
  if (!arV.isNull() && !arV.is<bool>()) SKIP("acceptRetained not a boolean");
  tag->acceptRetained = arV.isNull() ? false : arV.as<bool>();

  const char* topic = str_or_null(v["topic"]);
  if (topic == NULL || topic[0] == '\0') SKIP("missing or empty topic");
  // Checked before uniqueness, so an invalid topic never reserves a topic.
  // Longer topics are dropped by the MQTT client on receive (TAG_TOPIC_MAX_LEN).
  // Counted in bytes, as the client does.
  static_assert(TAG_TOPIC_MAX_LEN == 127, "update the fault text below");
  if (strlen(topic) > TAG_TOPIC_MAX_LEN) SKIP("topic longer than 127 chars");
  // '+' and '#' are filter wildcards: invalid in a PUBLISH topic; a SUBSCRIBE
  // tag would never match tag_find_by_topic (exact compare), and overlapping
  // subscriptions can make a broker deliver one command twice. A topic
  // starting with '$' is allowed (e.g. AWS IoT "$aws/things/..." topics).
  if (strpbrk(topic, "+#") != NULL) SKIP("topic contains MQTT wildcard (+ or #)");

  // Uniqueness against the tags accepted so far: the first one wins, a later
  // duplicate is skipped. Topics (ISS-003, ISS-013): the subscriber resolves
  // a command by topic (tag_find_by_topic, first match), so a second command
  // tag with the same topic would never be written, and a PUBLISH tag sharing
  // a SUBSCRIBE tag's topic would feed the gateway its own telemetry as
  // commands. Exact, case-sensitive compare, as MQTT topics are. A duplicate
  // tagId is reported in preference to a duplicate topic.
  // Cost: one pass over the accepted tags per tag, O(n^2) integer compares
  // overall (the same bound the tagId check always had); strcmp only on a
  // hash match. CONFIG_TAGS_MAX_BYTES (256 KB) limits a file to a few
  // thousand valid tags, i.e. some 10^7 integer compares at worst.
  uint32_t hash = topic_hash(topic);
  bool duplicateTopic = false;
  for (uint16_t i = 0; i < acceptedCount; i++) {
    if (accepted[i].tagId == tag->tagId) SKIP("duplicate tagId");
    if (!duplicateTopic && acceptedHashes[i] == hash && strcmp(accepted[i].topic, topic) == 0) {
      duplicateTopic = true;
    }
  }
  if (duplicateTopic) SKIP("duplicate topic");
#undef SKIP

  tag->name = dup_str(str_or_null(v["name"]));
  tag->unit = dup_str(str_or_null(v["unit"]));
  tag->topic = dup_str(topic);
  if (tag->name == NULL || tag->unit == NULL || tag->topic == NULL) {
    free_tag_strings(tag);
    return TAG_PARSE_NO_MEMORY;
  }

  if (unknownSource) config_status_add_fault(st, "%s: unknown source, default used", label);
  if (unknownTopicType) config_status_add_fault(st, "%s: unknown topicType, default used", label);
  if (unknownAccess) config_status_add_fault(st, "%s: unknown access, default used", label);
  if (unknownWordOrder) config_status_add_fault(st, "%s: unknown wordOrder, default used", label);
  acceptedHashes[acceptedCount] = hash;
  return TAG_PARSE_OK;
}

void config_tags_fallback(config_tag_list_t* out, config_status_t* st,
                          const char* reason) {
  config_tag_list_free(out);
  if (st == NULL) return;
  st->tagsLoaded = 0;
  st->tagsSource = CONFIG_SOURCE_DEFAULTS;
  config_status_add_file_fault(st, "tag_config.json: %s, 0 tags",
                               reason != NULL ? reason : "unusable");
}

static sys_status_t parse_tags_doc(JsonDocument& doc, const char* text, size_t len,
                                   config_tag_list_t* out, config_status_t* st);

sys_status_t config_parse_tags(const char* text, size_t len,
                               config_tag_list_t* out, config_status_t* st) {
  if (out == NULL || st == NULL) return SYS_ERR_INVALID_PARAM;
  out->tags = NULL;
  out->count = 0;
  st->tagsLoaded = 0;
  st->tagsSkipped = 0;

  if (text == NULL || len == 0) {
    config_tags_fallback(out, st, "missing or empty");
    return SYS_OK;
  }

  // Always through gJsonAllocator: it tells real allocation failures apart.
  JsonDocument doc(&gJsonAllocator);
  return parse_tags_doc(doc, text, len, out, st);
}

// text/len non-empty, out/st non-NULL and reset (checked by config_parse_tags).
// The tag strings are copied while `doc` is alive.
static sys_status_t parse_tags_doc(JsonDocument& doc, const char* text, size_t len,
                                   config_tag_list_t* out, config_status_t* st) {
  gJsonAllocator.resetFailed();
  DeserializationError err = deserializeJson(doc, text, len);
  if (err == DeserializationError::NoMemory) {
    config_tags_fallback(out, st, no_memory_reason(st));
    return SYS_OK;
  }
  if (err) {
    char reason[40];
    snprintf(reason, sizeof(reason), "bad JSON (%s)", err.c_str());
    config_tags_fallback(out, st, reason);
    return SYS_OK;
  }
  if (!doc.is<JsonArrayConst>()) {
    config_tags_fallback(out, st, "root not an array");
    return SYS_OK;
  }

  st->tagsSource = CONFIG_SOURCE_FILE;
  JsonArrayConst arr = doc.as<JsonArrayConst>();
  size_t total = arr.size();
  if (total == 0) return SYS_OK;

  // Memory for the tags grows with the file: failure is a file fault.
  size_t cap = total > UINT16_MAX ? UINT16_MAX : total;
  tag_config_t* tags = (tag_config_t*)calloc(cap, sizeof(tag_config_t));
  if (tags == NULL) {
    st->noMemory = true;
    config_tags_fallback(out, st, "not enough memory for tags");
    return SYS_OK;
  }
  out->tags = tags;
  // Topic hashes of the accepted tags (duplicate-topic check), freed below.
  uint32_t* hashes = (uint32_t*)calloc(cap, sizeof(uint32_t));
  if (hashes == NULL) {
    st->noMemory = true;
    config_tags_fallback(out, st, "not enough memory for tags");
    return SYS_OK;
  }

  size_t index = 0;
  for (JsonVariantConst v : arr) {
    if (index >= cap) break;
    tag_parse_result_t r =
        parse_one_tag(v, index, tags, hashes, out->count, &tags[out->count], st);
    if (r == TAG_PARSE_OK) {
      out->count++;
    } else if (r == TAG_PARSE_SKIP) {
      if (st->tagsSkipped < UINT16_MAX) st->tagsSkipped++;
    } else {
      free(hashes);
      st->tagsSkipped = 0;
      st->noMemory = true;
      config_tags_fallback(out, st, "not enough memory for tags");
      return SYS_OK;
    }
    index++;
  }
  free(hashes);
  if (total > cap) {
    size_t extra = total - cap;
    uint32_t skipped = (uint32_t)st->tagsSkipped + (uint32_t)extra;
    st->tagsSkipped = skipped > UINT16_MAX ? UINT16_MAX : (uint16_t)skipped;
    config_status_add_file_fault(st, "tag_config.json: more than %u tags, rest skipped",
                                 (unsigned)UINT16_MAX);
  }

  if (out->count == 0) {
    free(out->tags);
    out->tags = NULL;
  }
  st->tagsLoaded = out->count;
  return SYS_OK;
}
