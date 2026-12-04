#ifndef WIFI_SERVICE_H
#define WIFI_SERVICE_H

#include <WiFi.h>
#include "system_err.h"


typedef enum{
  WIFI_CONNECTION_STATE_IDLE = 150,
  WIFI_CONNECTION_STATE_CONNECTING = 151,
  WIFI_CONNECTION_STATE_CONNECTED = 152, 
  WIFI_CONNECTION_STATE_RETRY_WAIT = 153,
  WIFI_CONNECTION_STATE_GOT_IP = 154
} connection_state_t;

// Module lifecycle state. 160..163: the network range (connection states are
// 150..154); was 200..203, which clashed with the protocol dispatcher (ISS-022).
typedef enum{
  WIFI_STATE_DEINITIALIZED = 160,
  WIFI_STATE_INITIALIZED = 161,
  WIFI_STATE_RUNNING = 162,
  WIFI_STATE_STOPPED = 163
} wifi_state_t;

typedef struct{
  const char *ssid;
  const char *password;
  bool autoReconnect;
  uint32_t reconnectTimeoutMs;
  // wifi_mode_t mode;
} app_wifi_config_t;

sys_status_t wifi_init(const app_wifi_config_t* cfg);
/* From INITIALIZED or STOPPED, with no previous task alive (else SYS_ERR_INVALID_STATE).
 * Drops events queued before the last stop and connects the STA. */
sys_status_t wifi_start(void);
/* Bounded (WIFI_STOP_TIMEOUT_MS in wifi_service.cpp): returns when the task has exited.
 * The task disconnects the STA (soft-AP stays up), stops the reconnect timer and posts
 * APP_EVENT_NETWORK_DOWN if it had an IP. SYS_OK on a stopped/initialised service.
 * SYS_ERR_TIMEOUT: the task is still running; state stays RUNNING, call again.
 * Not from the Wi-Fi event handler or timer callbacks (blocks). */
sys_status_t wifi_stop(void);
bool wifi_is_connected(void);
connection_state_t wifi_get_connection_state(void);

#endif