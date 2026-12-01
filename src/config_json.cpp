// Running system configuration -> system_config.json schema (ISS-029).
// No Arduino / LittleFS / FreeRTOS includes here (see config_json.h).

#include "config_json.h"

#include <string.h>

const char* config_serial_mode_name(config_serial_mode_t mode) {
  switch (mode) {
    case CONFIG_SERIAL_8E1: return "SERIAL_8E1";
    case CONFIG_SERIAL_8O1: return "SERIAL_8O1";
    case CONFIG_SERIAL_8N2: return "SERIAL_8N2";
    case CONFIG_SERIAL_8N1:
    default: return "SERIAL_8N1";
  }
}

namespace {

// Collects failed writes: every set() and to<JsonObject>() can run out of
// memory; one flag avoids a check after each line.
struct Writer {
  bool ok = true;

  JsonObject section(JsonObject root, const char* key) {
    JsonObject o = root[key].to<JsonObject>();
    if (o.isNull()) ok = false;
    return o;
  }

  // Fixed char buffers are passed with their size: ArduinoJson would store a
  // `const char[N]` by pointer with length N-1 (it treats it as a string
  // literal). JsonString with an explicit length is copied.
  void str(JsonObject o, const char* key, const char* buf, size_t cap) {
    if (o.isNull()) return;
    size_t len = strnlen(buf, cap);
    if (!o[key].set(JsonString(buf, len))) ok = false;
  }

  template <typename T>
  void val(JsonObject o, const char* key, T v) {
    if (o.isNull()) return;
    if (!o[key].set(v)) ok = false;
  }
};

}  // namespace

sys_status_t config_system_to_json(const config_system_t* cfg, JsonObject obj) {
  if (cfg == NULL || obj.isNull()) return SYS_ERR_INVALID_PARAM;
  obj.clear();
  Writer w;

  JsonObject wifi = w.section(obj, "wifi");
  w.str(wifi, "ssid", cfg->wifi.ssid, sizeof(cfg->wifi.ssid));
  w.str(wifi, "password", cfg->wifi.password, sizeof(cfg->wifi.password));
  w.val(wifi, "autoReconnect", cfg->wifi.autoReconnect);
  w.val(wifi, "reconnectTimeoutMs", cfg->wifi.reconnectTimeoutMs);

  JsonObject mqtt = w.section(obj, "mqtt");
  w.str(mqtt, "broker", cfg->mqtt.broker, sizeof(cfg->mqtt.broker));
  w.val(mqtt, "port", cfg->mqtt.port);
  w.str(mqtt, "username", cfg->mqtt.username, sizeof(cfg->mqtt.username));
  w.str(mqtt, "password", cfg->mqtt.password, sizeof(cfg->mqtt.password));
  w.str(mqtt, "clientId", cfg->mqtt.clientId, sizeof(cfg->mqtt.clientId));
  w.val(mqtt, "secure", cfg->mqtt.secure);
  w.val(mqtt, "cleanSession", cfg->mqtt.cleanSession);
  w.val(mqtt, "autoReconnect", cfg->mqtt.autoReconnect);
  w.val(mqtt, "keepAlive", cfg->mqtt.keepAlive);

  JsonObject mb = w.section(obj, "modbus");
  w.val(mb, "baudrate", cfg->modbus.baudrate);
  w.val(mb, "serialConfig", config_serial_mode_name(cfg->modbus.serialConfig));
  w.val(mb, "txPin", cfg->modbus.txPin);
  w.val(mb, "rxPin", cfg->modbus.rxPin);
  w.val(mb, "timeoutMs", cfg->modbus.timeoutMs);

  JsonObject acq = w.section(obj, "acquisition");
  w.val(acq, "scanIntervalMs", cfg->scanIntervalMs);

  JsonObject pub = w.section(obj, "publisher");
  w.val(pub, "publishIntervalMs", cfg->publishIntervalMs);

  JsonObject portal = w.section(obj, "portal");
  w.str(portal, "username", cfg->portalUsername, sizeof(cfg->portalUsername));
  w.str(portal, "password", cfg->portalPassword, sizeof(cfg->portalPassword));

  return w.ok ? SYS_OK : SYS_ERR_NO_MEMORY;
}
