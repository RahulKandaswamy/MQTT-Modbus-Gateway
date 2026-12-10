#ifndef WIFI_SERVICE_H
#define WIFI_SERVICE_H

#include <WiFi.h>
#include "system_err.h"
#include "wifi_fsm.h"  // connection_state_t (WIFI_CONNECTION_STATE_*, 150..154)

// Module lifecycle state. 160..163: the network range (connection states are
// 150..154); was 200..203, which clashed with the protocol dispatcher (ISS-022).
typedef enum{
  WIFI_STATE_DEINITIALIZED = 160,
  WIFI_STATE_INITIALIZED = 161,
  WIFI_STATE_RUNNING = 162,
  WIFI_STATE_STOPPED = 163
} wifi_state_t;

typedef struct{
  const char *ssid;       // NULL or "": the station is disabled (hotspot only)
  const char *password;
  bool autoReconnect;     // false: no retry after a failure or a lost link (ADR 0014)
  uint32_t reconnectTimeoutMs;  // retry delay (clamped to WIFI_FSM_MAX_DELAY_MS)
  // wifi_mode_t mode;
} app_wifi_config_t;

/* Brings up the soft-AP (setup hotspot) and prepares the station. With an
 * empty SSID the station is disabled for this boot (wifi_station_disabled());
 * the hotspot and the portal still come up. */
sys_status_t wifi_init(const app_wifi_config_t* cfg);
/* From INITIALIZED or STOPPED, with no previous task alive (else SYS_ERR_INVALID_STATE).
 * Drops events queued before the last stop and connects the STA (unless disabled). */
sys_status_t wifi_start(void);
/* Bounded (WIFI_STOP_TIMEOUT_MS in wifi_service.cpp): returns when the task has exited.
 * The task disconnects the STA (soft-AP stays up) and posts APP_EVENT_NETWORK_DOWN if it
 * had announced NETWORK_UP. SYS_OK on a stopped/initialised service.
 * SYS_ERR_TIMEOUT: the task is still running; state stays RUNNING, call again.
 * Not from the Wi-Fi event handler or other callbacks (blocks). */
sys_status_t wifi_stop(void);
bool wifi_is_connected(void);
/* Station state machine state (include/wifi_fsm.h); any task. */
connection_state_t wifi_get_connection_state(void);
/* true when wifi_init() found an empty SSID: the station is never started in
 * this boot (no WiFi.begin()), only the hotspot runs. Any task, after init. */
bool wifi_station_disabled(void);

#endif
