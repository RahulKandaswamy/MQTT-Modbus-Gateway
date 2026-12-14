#ifndef WIFI_SERVICE_H
#define WIFI_SERVICE_H

#include <WiFi.h>
#include "system_err.h"
#include "wifi_fsm.h"  // connection_state_t (WIFI_CONNECTION_STATE_*, 150..154)
#include "wifi_link.h"  // published state + level + GOT_IP counter (ISS-040)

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
 * the hotspot and the portal still come up.
 * Hotspot SSID "Xpredict_Gateway_XXXX" and password are per unit, derived from
 * the factory MAC and the build's secret key (ISS-020, ADR 0020,
 * include/wifi_hotspot_cred.h); SSID and MAC are logged, the password is
 * printed on USB serial only, with the key fingerprint. The soft-AP only ever
 * beacons with the derived config. If the factory MAC cannot be read or the
 * soft-AP fails to start, the hotspot stays off for this boot (ERROR log,
 * Wi-Fi in STA mode, still SYS_OK: the station runs). SYS_ERR_FAIL if the
 * driver cannot start, or an AP cannot be switched off (Wi-Fi stopped). */
sys_status_t wifi_init(const app_wifi_config_t* cfg);
/* From INITIALIZED or STOPPED, with no previous task alive (else SYS_ERR_INVALID_STATE).
 * Drops events queued before the last stop and connects the STA (unless disabled). */
sys_status_t wifi_start(void);
/* Bounded (WIFI_STOP_TIMEOUT_MS in wifi_service.cpp): returns when the task has exited.
 * The task disconnects the STA (soft-AP, if up, stays up) and posts APP_EVENT_NETWORK_DOWN if it
 * had announced NETWORK_UP. SYS_OK on a stopped/initialised service.
 * SYS_ERR_TIMEOUT: the task is still running; state stays RUNNING, call again.
 * Not from the Wi-Fi event handler or other callbacks (blocks). */
sys_status_t wifi_stop(void);
/* Station state machine state (include/wifi_fsm.h); any task. IDLE before
 * wifi_init(). */
connection_state_t wifi_get_connection_state(void);

/**
 * Station link as announced to the system (ISS-040), one consistent snapshot.
 *
 * up: APP_EVENT_NETWORK_UP was announced (the station entered GOT_IP) and not
 *   yet matched by APP_EVENT_NETWORK_DOWN (LOST_IP, DISCONNECTED, a loss found
 *   by the link check, a recovery, or the task's STOP step after wifi_stop()).
 *   Equal to wifi_get_connection_state() == WIFI_CONNECTION_STATE_GOT_IP
 *   (include/wifi_link.h).
 * gotIpCount: +1 per announced NETWORK_UP, never reset during a boot (not by
 *   wifi_stop()/wifi_start() either); wraps after 2^32 links, so compare with
 *   !=. A changed count means a renewed link (e.g. restart MQTT), even if a
 *   NETWORK_DOWN/NETWORK_UP pair was missed in between.
 *
 * Both are updated BEFORE the matching APP_EVENT_NETWORK_UP / _DOWN is
 * posted. The events only wake readers: a reader that polls this getter
 * corrects an event lost on a full event loop queue.
 *
 * Safe from any task (short critical section, never blocks); valid before
 * wifi_init() (false / 0). Either pointer may be NULL to skip that value.
 */
void wifi_get_link(bool *up, uint32_t *gotIpCount);
/* true when wifi_init() found an empty SSID: the station is never started in
 * this boot (no WiFi.begin()), only the hotspot (if up) runs. Any task, after init. */
bool wifi_station_disabled(void);

#endif
