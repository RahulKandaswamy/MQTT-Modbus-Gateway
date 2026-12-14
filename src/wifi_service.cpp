#include "wifi_service.h"
#include "logger.h"
#include "system_events.h"
#include "event_service.h"
#include <esp_err.h>
#include <esp_wifi.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/queue.h"

#include "system_task.h"
#include "system_watch.h"
#include "wifi_hotspot_cred.h"
#include <esp_mac.h>

/* The hotspot secret key (ISS-020, ADR 0020): generated into the build
 * directory by scripts/hotspot_key_embed.py (pre-script of the firmware envs)
 * from secrets/hotspot_key.txt or GATEWAY_HOTSPOT_KEY_HEX. Never in git. */
#if !__has_include("hotspot_key.h")
#error "hotspot_key.h missing: the firmware env must run scripts/hotspot_key_embed.py (extra_scripts) with a key in secrets/hotspot_key.txt or GATEWAY_HOTSPOT_KEY_HEX (ADR 0020)"
#endif
#include "hotspot_key.h"
#if !defined(GATEWAY_HOTSPOT_KEY_BYTES) || !defined(GATEWAY_HOTSPOT_KEY_LEN)
#error "hotspot_key.h does not define GATEWAY_HOTSPOT_KEY_BYTES / GATEWAY_HOTSPOT_KEY_LEN: rebuild with scripts/hotspot_key_embed.py (ADR 0020)"
#endif
static_assert(GATEWAY_HOTSPOT_KEY_LEN == WIFI_HOTSPOT_KEY_LEN, "hotspot key must be 32 bytes");

#define MODULE "WIFI"

/**
 * @file wifi_service.cpp
 * @brief Wi-Fi station manager: the adapter around the pure state machine in
 * src/wifi_fsm.cpp (transition table in include/wifi_fsm.h, ISS-044).
 *
 * The Arduino event handler only queues STA events. The wifi task is the only
 * caller of wifi_fsm_step(), WiFi.begin() and WiFi.disconnect() and the only
 * poster of NETWORK_UP / NETWORK_DOWN. It feeds each queued event, then a
 * TICK (deadlines: the 30 s connect time limit and the retry time) after
 * every receive, so a deadline is acted on at most WIFI_RX_TIMEOUT_MS late,
 * then (GOT_IP / CONNECTED) a link check that catches lost events.
 * There is no FreeRTOS timer (the retry timer was replaced by the deadline).
 */

/* Event queue receive timeout of the task loop: how long a stop request can go
 * unnoticed while no event arrives (stop() cannot wake a queue receive), and
 * the TICK period (deadline resolution). */
#define WIFI_RX_TIMEOUT_MS 1000u

/* event_post() blocks up to this long when the default event loop queue is full
 * (eventPostTicksPeriod in event_service.cpp). */
#define WIFI_EVENT_POST_WAIT_MS 500u

/* Allowance for one driver call group (Arduino-ESP32 2.0.17): WiFi.begin() with
 * the status checks after it (and, rarely, an esp_wifi_connect(), see
 * wifi_call_begin), WiFi.disconnect() or WiFi.disconnect(true), or the link
 * check's reads (wifi_read_link, in a step that calls nothing else). A mode change
 * (esp_wifi_set_mode AP <-> AP+STA; the soft-AP stays up; none without the
 * hotspot, where STA_OFF is a plain disconnect), a few esp_wifi_*
 * requests served by the Wi-Fi driver task and one DHCP client start/stop
 * through the lwIP thread. None of them waits for the connection (no
 * waitForConnectResult); normally milliseconds. Estimate, not measured. */
#define WIFI_DRIVER_CALL_MS 2000u

/* One log line: a logger mutex wait plus one blocked USB-CDC write (both
 * LOGGER_LOCK_TIMEOUT_MS = 100 ms, as counted in acquisition.cpp). */
#define WIFI_LOG_LINE_MS (2u * LOGGER_LOCK_TIMEOUT_MS)

/* Log lines in one wifi_step() (with the begin result it feeds back), worst
 * case: START/retry ending in BEGIN_CONNECTED = "Connecting" + "Already
 * connected" + event_post's own error line + our post WARN = 4. The others
 * write fewer: begin with a stale status = "Connecting" + stale WARN +
 * esp_wifi_connect WARN + "WiFi.begin failed" = 4 (no post); GOT_IP / a lost
 * link = 1 + 2 around the post; a lost event found by the link check = its
 * WARN + 1 + 2 around the post = 4; time limit = 1 + a disconnect WARN;
 * recovery = 1 + 2 around the post + a disconnect WARN = 4; STOP = 2 around
 * the post + a disconnect WARN. */
#define WIFI_STEP_LOG_LINES 4u

/* Longest wifi_step(): at most one driver call group (no output carries BEGIN
 * together with DISCONNECT / STA_OFF, wifi_fsm.h), at most one event_post()
 * (UP and DOWN never in one output) and WIFI_STEP_LOG_LINES lines:
 * 2 + 0.5 + 0.8 = 3.3 s. The task's cleanup is one wifi_step(STOP) (post DOWN
 * + WiFi.disconnect(true) + 3 lines = 3.1 s), covered too. */
#define WIFI_STEP_GAP_MS (WIFI_DRIVER_CALL_MS + WIFI_EVENT_POST_WAIT_MS + \
                          WIFI_STEP_LOG_LINES * WIFI_LOG_LINE_MS)

/* Longest legitimate gap between two beats of the wifi task. The loop calls
 * system_task_should_run(&gTask) (which beats) before and after every 1 s
 * receive, between the event step and the TICK step and before the link
 * check, so a gap is one receive or one wifi_step() (the link check counts as
 * one); the step is the longer one (3.3 s). */
#define WIFI_LONGEST_GAP_MS WIFI_STEP_GAP_MS

static_assert(WIFI_LONGEST_GAP_MS >= WIFI_RX_TIMEOUT_MS,
              "WIFI_LONGEST_GAP_MS must be the longest gap between beats");

/* Scheduling allowance on a busy core 1 (as in acquisition.cpp). */
#define WIFI_STOP_SCHED_MARGIN_MS 1000u

/* Bound for wifi_stop(): 9 s. After the stop request the task finishes what
 * it is in: the 1 s receive or one wifi_step() (3.3 s); every one of them is
 * followed by a run flag check, so only one can follow the request; both are
 * counted anyway (simple, conservative). Then the cleanup step (3.3 s) and the
 * exit, which logs nothing (system_task_exit() does not log). Plus 1 s
 * scheduling: 1 + 3.3 + 3.3 + 1 = 8.6 s <= 9 s (was 7.6 s with the retry
 * timer: the step gained one event post and its lines, the timer stop is
 * gone). A literal, so that the assert below fails when a step grows.
 * Not covered: a log line blocked on a full USB-CDC buffer for longer than the
 * HWCDC tx timeout (ISS-024), or a driver call slower than WIFI_DRIVER_CALL_MS;
 * stop() then returns SYS_ERR_TIMEOUT and can be called again. */
#define WIFI_STOP_TIMEOUT_MS 9000u

static_assert(WIFI_STOP_TIMEOUT_MS >= WIFI_RX_TIMEOUT_MS + WIFI_STEP_GAP_MS + WIFI_STEP_GAP_MS +
                                      WIFI_STOP_SCHED_MARGIN_MS,
              "wifi stop timeout must cover a receive, a step, the cleanup step and scheduling");
static_assert(WIFI_STOP_TIMEOUT_MS <= SYSTEM_TASK_MAX_STOP_TIMEOUT_MS,
              "system_task_stop clamps longer timeouts");

/* Software watchdog (ISS-005): 15 s, 4.5x the longest gap (3.3 s; normally
 * well under 1 s) and above the stop bound (9 s). Restarts on a Wi-Fi driver,
 * lwIP or event loop call that never returns, or a loop that stops checking
 * the run flag. Covers the wifi task only: the Arduino event handler runs on
 * another task, and the soft-AP and portal do not depend on this task. A
 * station that never makes progress is not a hang: the connect time limit
 * (WIFI_CONNECT_TIMEOUT_MS) ends the attempt instead. */
#define WIFI_WATCH_BUDGET_MS 15000u

static_assert(WIFI_WATCH_BUDGET_MS >= 4u * WIFI_LONGEST_GAP_MS,
              "wifi watchdog budget must leave a wide margin over the longest gap between beats");
static_assert(WIFI_WATCH_BUDGET_MS >= 3u * WIFI_RX_TIMEOUT_MS,
              "wifi watchdog budget must leave a wide margin over one queue receive");
static_assert(WIFI_WATCH_BUDGET_MS > WIFI_STOP_TIMEOUT_MS,
              "a stop that wifi_stop() still waits for must not trip the watchdog");
static_assert(WIFI_WATCH_BUDGET_MS >= SYSTEM_WATCH_MIN_BUDGET_MS &&
              WIFI_WATCH_BUDGET_MS <= SYSTEM_WATCH_MAX_BUDGET_MS,
              "system_task_set_watch rejects this budget");

// Queue message: an STA event (WIFI_FSM_EV_START / _STA_CONNECTED / _GOT_IP /
// _LOST_IP / _DISCONNECTED, ids 170..174) and the disconnect reason.
typedef struct {
  wifi_fsm_event_t event;
  uint8_t reason;  // wifi_err_reason_t, DISCONNECTED only
} wifi_msg_t;

// Per-unit setup hotspot (ISS-020, ADR 0020): SSID and password derived in
// wifi_init() from the factory MAC and the build's secret key
// (include/wifi_hotspot_cred.h, same as scripts/hotspot_password.py).
static const uint8_t kHotspotKey[GATEWAY_HOTSPOT_KEY_LEN] = GATEWAY_HOTSPOT_KEY_BYTES;
// Written in wifi_init() before the soft-AP starts, read-only afterwards
// (log lines). Empty: no hotspot in this boot.
static char gApSsid[WIFI_HOTSPOT_SSID_SIZE] = "";
// true: the soft-AP runs with this unit's derived config. false (factory MAC
// unreadable, or the AP failed to start): no hotspot in this boot, the
// driver runs in STA mode only. Written in wifi_init() before the task can
// exist, read by the wifi task.
static volatile bool gHotspotUp = false;

static app_wifi_config_t gConfig;

static QueueHandle_t xWifiQueueHandle = NULL;
static system_task_t gTask;

// The state machine. Written by the wifi task, and by wifi_start() while no
// task is alive (phase IDLE). Settings and the disabled flag are written once
// in wifi_init(), before the task can exist.
static wifi_fsm_t gFsm;
static wifi_fsm_settings_t gFsmSettings;
static volatile bool gStationDisabled = false;
// Why the last WiFi.begin() failed (static text), for its log line.
static const char* gBeginFailReason = "";

static wifi_state_t gWifiState = WIFI_STATE_DEINITIALIZED;

// Published station state, "network up" level and GOT_IP counter (ISS-040,
// include/wifi_link.h): one snapshot for wifi_get_connection_state() and
// wifi_get_link(). Written by the wifi task (and wifi_start() while no task is
// alive), read from any task: only under gWifiStateMux. Statically
// initialised: valid before wifi_init().
static wifi_link_t gLink = WIFI_LINK_INIT;
static portMUX_TYPE gWifiStateMux = portMUX_INITIALIZER_UNLOCKED;

// --- Thread Safe State Management ---
connection_state_t wifi_get_connection_state(void){
  portENTER_CRITICAL(&gWifiStateMux);
  connection_state_t stateCopy = gLink.state;
  portEXIT_CRITICAL(&gWifiStateMux);
  return stateCopy;
}

void wifi_get_link(bool *up, uint32_t *gotIpCount){
  portENTER_CRITICAL(&gWifiStateMux);
  wifi_link_t copy = gLink;
  portEXIT_CRITICAL(&gWifiStateMux);
  if(up != NULL) *up = copy.up;
  if(gotIpCount != NULL) *gotIpCount = copy.gotIpCount;
}

// After every FSM step, before its posts: state, level and counter together.
static void wifi_publish_link(connection_state_t newState, uint8_t actions){
  portENTER_CRITICAL(&gWifiStateMux);
  wifi_link_publish(&gLink, newState, actions);
  portEXIT_CRITICAL(&gWifiStateMux);
}

bool wifi_station_disabled(void){
  return gStationDisabled;
}

// The post only wakes the supervisor: the level and the counter are already
// published (wifi_publish_link), so a lost event is corrected by the
// supervisor polling wifi_get_link() (ISS-040).
static void wifi_post(int32_t eventId, const char* name){
  if(event_post(APP_EVENTS, eventId, NULL, 0) != SYS_OK){
    LOG_WARN(MODULE, "%s post failed, supervisor polls the link (ISS-040)", name);
  }
}

// The pure code mirrors these wl_status_t values (WiFiType.h).
static_assert(WIFI_FSM_WL_CONNECTED == (int)WL_CONNECTED, "wl_status_t changed");
static_assert(WIFI_FSM_WL_CONNECT_FAILED == (int)WL_CONNECT_FAILED, "wl_status_t changed");

// Link level straight from the driver and the interface; never stale (unlike
// WiFi.status(), see wifi_fsm_begin_result). associated: the driver has an
// access point. hasIp: Arduino's STA_HAS_IP_BIT (set on GOT_IP, cleared on
// every DISCONNECTED / LOST_IP / STA_STOP in 2.0.17; the Arduino event queue
// waits forever, so it loses no event) and a non-zero interface address.
static void wifi_read_link(bool* associated, bool* hasIp){
  wifi_ap_record_t ap;
  *associated = esp_wifi_sta_get_ap_info(&ap) == ESP_OK;
  *hasIp = (WiFi.getStatusBits() & STA_HAS_IP_BIT) != 0 && (uint32_t)WiFi.localIP() != 0;
}

// WiFi.begin(); what its result means is decided by wifi_fsm_begin_result()
// (host-tested table in wifi_fsm.h).
static wifi_fsm_event_t wifi_call_begin(void){
  int before = (int)WiFi.status();
  int r = (int)WiFi.begin(gConfig.ssid, gConfig.password);
  bool associated = false, hasIp = false;
  if(r == WIFI_FSM_WL_CONNECTED){
    wifi_read_link(&associated, &hasIp);
  }
  uint32_t pwLen = gConfig.password != NULL ? (uint32_t)strlen(gConfig.password) : 0u;
  wifi_begin_decision_t d = wifi_fsm_begin_result(r, before, associated, hasIp, pwLen);

  if(d.directConnect){
    LOG_WARN(MODULE, "WiFi.begin skipped the connect (stale WL_CONNECTED); connecting directly");
    esp_err_t err = esp_wifi_connect();
    if(err != ESP_OK){
      LOG_WARN(MODULE, "esp_wifi_connect failed (%s)", esp_err_to_name(err));
    }
    d = wifi_fsm_direct_connect_result(err == ESP_OK);
  }
  gBeginFailReason = wifi_fsm_begin_fail_text(d.fail);
  return d.event;
}

static void wifi_log(const wifi_fsm_out_t& o, wifi_fsm_event_t ev, uint8_t reason,
                     connection_state_t before){
  const unsigned long retryMs = (unsigned long)gFsmSettings.retryMs;
  const unsigned long limitS = (unsigned long)(gFsmSettings.connectTimeoutMs / 1000u);
  const bool hasReason = o.log == WIFI_LOG_DISCONNECTED_RETRY || o.log == WIFI_LOG_DISCONNECTED_GIVE_UP ||
                         o.log == WIFI_LOG_DISCONNECTED_WAITING;
  // reason 0: synthesized by the link check (a lost event), not from the driver.
  const char* reasonName = !hasReason ? ""
                           : reason == 0 ? "link check"
                                         : WiFi.disconnectReasonName((wifi_err_reason_t)reason);
  switch(o.log){
    case WIFI_LOG_NONE:
    case WIFI_LOG_STOPPED:
      break;
    case WIFI_LOG_IGNORED:
      LOG_DEBUG(MODULE, "%s ignored in %s", wifi_fsm_event_name(ev), wifi_fsm_state_name(before));
      break;
    case WIFI_LOG_STATION_DISABLED:
      if(gHotspotUp){
        LOG_WARN(MODULE, "Station disabled: wifi.ssid is empty. Hotspot '%s' and the portal stay up", gApSsid);
      } else {
        LOG_ERROR(MODULE, "Station disabled: wifi.ssid is empty and the hotspot is off (see the boot log): "
                          "no network access, USB needed");
      }
      break;
    case WIFI_LOG_CONNECTING:
      LOG_INFO(MODULE, "Connecting to '%s'...", gConfig.ssid);
      break;
    case WIFI_LOG_RECONNECTING:
      LOG_INFO(MODULE, "Reconnecting to '%s'...", gConfig.ssid);
      break;
    case WIFI_LOG_RECONNECTING_QUIET:
      LOG_DEBUG(MODULE, "Reconnecting to '%s'...", gConfig.ssid);
      break;
    case WIFI_LOG_BEGIN_FAILED_RETRY:
      // First failure, then at most once per WIFI_FSM_BEGIN_FAIL_LOG_MS (wifi_fsm.h).
      LOG_WARN(MODULE, "Station not connecting: WiFi.begin failed (%s, %lu in a row); retry every %lu ms",
               gBeginFailReason, (unsigned long)gFsm.beginFailures, retryMs);
      break;
    case WIFI_LOG_BEGIN_FAILED_QUIET:
      LOG_DEBUG(MODULE, "WiFi.begin failed (%s, %lu in a row)", gBeginFailReason,
                (unsigned long)gFsm.beginFailures);
      break;
    case WIFI_LOG_BEGIN_FAILED_GIVE_UP:
      LOG_WARN(MODULE, "Station not connecting: WiFi.begin failed (%s); auto-reconnect off, no retry",
               gBeginFailReason);
      break;
    case WIFI_LOG_ASSOCIATED:
      LOG_INFO(MODULE, "Associated with '%s' on channel %d; waiting for an IP", WiFi.SSID().c_str(),
               (int)WiFi.channel());
      break;
    case WIFI_LOG_GOT_IP:
      LOG_INFO(MODULE, "Got IP %s, gateway %s, DNS %s", WiFi.localIP().toString().c_str(),
               WiFi.gatewayIP().toString().c_str(), WiFi.dnsIP().toString().c_str());
      break;
    case WIFI_LOG_ALREADY_CONNECTED:
      LOG_INFO(MODULE, "Already connected, IP %s", WiFi.localIP().toString().c_str());
      break;
    case WIFI_LOG_LOST_IP:
      if(gFsmSettings.autoReconnect){
        LOG_WARN(MODULE, "Lost IP address; waiting up to %lu s for DHCP", limitS);
      } else {
        LOG_WARN(MODULE, "Lost IP address; waiting for DHCP (auto-reconnect off: no time limit)");
      }
      break;
    case WIFI_LOG_DISCONNECTED_RETRY:
      LOG_WARN(MODULE, "Disconnected (reason %u: %s); retry in %lu ms", (unsigned)reason, reasonName, retryMs);
      break;
    case WIFI_LOG_DISCONNECTED_GIVE_UP:
      LOG_WARN(MODULE, "Disconnected (reason %u: %s); auto-reconnect off, not reconnecting "
               "(the Wi-Fi driver may still retry once by itself)", (unsigned)reason, reasonName);
      break;
    case WIFI_LOG_DISCONNECTED_WAITING:
      LOG_DEBUG(MODULE, "Disconnected (reason %u: %s) while waiting to retry", (unsigned)reason, reasonName);
      break;
    case WIFI_LOG_TIMEOUT_RETRY:
      LOG_WARN(MODULE, "No %s within %lu s; retry in %lu ms",
               before == WIFI_CONNECTION_STATE_CONNECTED ? "IP address" : "connection", limitS, retryMs);
      break;
    case WIFI_LOG_TIMEOUT_GIVE_UP:
      // No driver-retry note: our disconnect has reason ASSOC_LEAVE, which
      // Arduino never retries.
      LOG_WARN(MODULE, "No %s within %lu s; auto-reconnect off, not reconnecting",
               before == WIFI_CONNECTION_STATE_CONNECTED ? "IP address" : "connection", limitS);
      break;
    case WIFI_LOG_RECOVERED:
      LOG_WARN(MODULE, "Inconsistent station state (%d) recovered; %s", (int)before,
               gFsmSettings.autoReconnect ? "retrying" : "auto-reconnect off, not reconnecting");
      break;
  }
}

// One FSM step plus its actions. Runs on the wifi task only (and the begin
// result it feeds back is one more step inside the same call; a begin result
// never asks for another begin, see wifi_fsm.h).
static void wifi_step(wifi_fsm_event_t ev, uint8_t reason){
  connection_state_t before = gFsm.state;
  wifi_fsm_out_t o = wifi_fsm_step(&gFsm, &gFsmSettings, ev, (uint32_t)millis());
  // State, level and counter first, then the posts: a reader that reacts to
  // NETWORK_UP/DOWN (or polls after losing one) sees the matching link.
  wifi_publish_link(gFsm.state, o.actions);
  wifi_log(o, ev, reason, before);

  if(o.actions & WIFI_ACT_POST_DOWN){
    wifi_post(APP_EVENT_NETWORK_DOWN, "NETWORK_DOWN");
  }
  if(o.actions & WIFI_ACT_DISCONNECT){
    // Ends the attempt; STA stays enabled, the soft-AP (if up) stays up. Its
    // DISCONNECTED (ASSOC_LEAVE) is ignored by the FSM in RETRY_WAIT / IDLE.
    if(!WiFi.disconnect(false)){
      LOG_WARN(MODULE, "STA disconnect fail");
    }
  }
  if(o.actions & WIFI_ACT_STA_OFF){
    // With the hotspot: switches the STA off (mode AP+STA -> AP); the soft-AP
    // (setup portal) stays up. WiFi.begin() on the next start enables the STA
    // again. Without the hotspot (mode STA): only disconnect. disconnect(true)
    // would go to mode NULL, i.e. esp_wifi_stop() + esp_wifi_deinit(), and the
    // next begin() would re-init the driver (reloading its NVS config); the STA
    // staying enabled but unconnected is harmless (auto-reconnect is off).
    if(!WiFi.disconnect(gHotspotUp)){
      LOG_WARN(MODULE, "STA disconnect fail");
    }
  }
  if(o.actions & WIFI_ACT_BEGIN){
    wifi_fsm_event_t result = wifi_call_begin();
    wifi_step(result, 0);
  }
  if(o.actions & WIFI_ACT_POST_UP){
    wifi_post(APP_EVENT_NETWORK_UP, "NETWORK_UP");
  }
}

// Cleanup when the task leaves its loop (stop requested). Done here, not in
// wifi_stop(): this task is the only one that calls WiFi.begin(), so after its
// last loop iteration nothing can undo the cleanup, and it also happens when
// wifi_stop() timed out and the task finishes later. The STA_DISCONNECTED /
// LOST_IP that WiFi.disconnect() raises is no longer handled (the event handler
// drops events while stopping): STOP pairs an earlier NETWORK_UP itself so MQTT
// is stopped like on any other link loss.
static void wifi_task_cleanup(void){
  wifi_step(WIFI_FSM_EV_STOP, 0);
}

// Runs under system_task (ISS-006): tests the task's run flag, never gWifiState,
// which is RUNNING again after a quick stop->start. Each run flag check also beats
// the task's watchdog (WIFI_WATCH_BUDGET_MS).
static void wifiFSTMTask(void *pv){
  wifi_msg_t rx;
  while(system_task_should_run(&gTask)){
    // Short timeout: wifi_stop() cannot wake a queue receive (WIFI_RX_TIMEOUT_MS).
    bool got = xQueueReceive(xWifiQueueHandle, &rx, pdMS_TO_TICKS(WIFI_RX_TIMEOUT_MS)) == pdPASS;
    // A stop requested while blocked: do not act (WiFi.begin) on a late event.
    if(!system_task_should_run(&gTask)) break;
    if(got){
      wifi_step(rx.event, rx.reason);
      if(!system_task_should_run(&gTask)) break;
    }
    // Deadlines: connect time limit, retry time.
    wifi_step(WIFI_FSM_EV_TICK, 0);
    // Link check (GOT_IP and CONNECTED, once per pass): a DISCONNECTED /
    // LOST_IP lost to a full queue would otherwise leave GOT_IP with no link,
    // or CONNECTED waiting forever (no time limit with auto-reconnect off).
    if(gFsm.state == WIFI_CONNECTION_STATE_GOT_IP || gFsm.state == WIFI_CONNECTION_STATE_CONNECTED){
      if(!system_task_should_run(&gTask)) break;
      bool associated, hasIp;
      wifi_read_link(&associated, &hasIp);
      wifi_fsm_event_t lost = wifi_fsm_link_check(&gFsm, associated, hasIp);
      if(lost != WIFI_FSM_EV_TICK){
        LOG_WARN(MODULE, "Link check: %s although no event said so (event lost)",
                 associated ? "no IP address" : "not associated");
        wifi_step(lost, 0);
      }
    }
  }

  wifi_task_cleanup();
  // Returning ends the task (system_task_exit), which releases wifi_stop().
}

// Arduino event task: only translates and queues STA events (no FSM logic here).
void wifiEventHandler(WiFiEvent_t event, WiFiEventInfo_t info){
  wifi_msg_t tx = {};
  switch(event){
    // STA Events
    case ARDUINO_EVENT_WIFI_STA_CONNECTED:
      tx.event = WIFI_FSM_EV_STA_CONNECTED;
      break;
    case ARDUINO_EVENT_WIFI_STA_GOT_IP:
      tx.event = WIFI_FSM_EV_GOT_IP;
      break;
    case ARDUINO_EVENT_WIFI_STA_DISCONNECTED:
      tx.event = WIFI_FSM_EV_DISCONNECTED;
      tx.reason = info.wifi_sta_disconnected.reason;
      break;
    case ARDUINO_EVENT_WIFI_STA_LOST_IP:
      tx.event = WIFI_FSM_EV_LOST_IP;
      break;

    // AP Events
    case ARDUINO_EVENT_WIFI_AP_START:
      LOG_INFO(MODULE, "SoftAP Started (SSID: %s, IP: %s)", gApSsid, WiFi.softAPIP().toString().c_str());
      return;
    case ARDUINO_EVENT_WIFI_AP_STOP:
      LOG_INFO(MODULE, "SoftAP Stopped");
      return;
    case ARDUINO_EVENT_WIFI_AP_STACONNECTED:
      LOG_INFO(MODULE, "SoftAP Client Connected | MAC: %02X:%02X:%02X:%02X:%02X:%02X (AID: %d)",
               info.wifi_ap_staconnected.mac[0], info.wifi_ap_staconnected.mac[1],
               info.wifi_ap_staconnected.mac[2], info.wifi_ap_staconnected.mac[3],
               info.wifi_ap_staconnected.mac[4], info.wifi_ap_staconnected.mac[5],
               info.wifi_ap_staconnected.aid);
      return;
    case ARDUINO_EVENT_WIFI_AP_STADISCONNECTED:
      LOG_INFO(MODULE, "SoftAP Client Disconnected | MAC: %02X:%02X:%02X:%02X:%02X:%02X (AID: %d)",
               info.wifi_ap_stadisconnected.mac[0], info.wifi_ap_stadisconnected.mac[1],
               info.wifi_ap_stadisconnected.mac[2], info.wifi_ap_stadisconnected.mac[3],
               info.wifi_ap_stadisconnected.mac[4], info.wifi_ap_stadisconnected.mac[5],
               info.wifi_ap_stadisconnected.aid);
      return;
    default:
        return;
  }

  // Arduino event task; keeps running after the wifi task has exited. STA events
  // while stopped (e.g. raised by WiFi.disconnect() in the task's cleanup) are
  // dropped: nobody drains the queue then. Any that slip in during a stop are
  // cleared by wifi_start().
  if(!system_task_should_run(&gTask)) return;

  if(xQueueSend(xWifiQueueHandle, &tx, 0) != pdPASS ){
    LOG_ERROR(MODULE, "message post into queue fail");
    return;
  }
}

/* Reads the factory MAC and derives this unit's hotspot SSID (into gApSsid) and
 * password (ISS-020, ADR 0020). Prints SSID, MAC and password once for the
 * installer's label.
 *
 * esp_efuse_mac_get_default(): the factory MAC from eFuse (the "base" MAC,
 * = the STA MAC; the soft-AP MAC is base + 1). Not esp_read_mac(): that would
 * follow a custom base MAC set with esp_base_mac_addr_set(); the password must
 * stay tied to the chip. IDF 4.4 (Arduino-ESP32 2.0.17) has no ESP_MAC_BASE.
 *
 * false (MAC unreadable or implausible: all 0, all FF, multicast): no hotspot
 * in this boot, ERROR log. Never a fixed or shared fallback password: that is
 * what ISS-020 removed. A failed factory-MAC read means broken eFuse, on which
 * the Wi-Fi driver itself depends; a retry would read the same bits. The
 * station still connects if configured, so the portal stays reachable on the
 * site LAN. */
static bool wifi_hotspot_prepare(char password[WIFI_HOTSPOT_PASS_SIZE]){
  uint8_t mac[WIFI_HOTSPOT_MAC_LEN] = {0};
  password[0] = '\0';
  esp_err_t err = esp_efuse_mac_get_default(mac);
  if(err != ESP_OK || !wifi_hotspot_mac_plausible(mac)){
    gApSsid[0] = '\0';
    LOG_ERROR(MODULE, "Factory MAC unreadable (%s, %02X:%02X:%02X:%02X:%02X:%02X): setup hotspot NOT started "
                      "(no shared fallback password, ADR 0020); portal only via the station",
              esp_err_to_name(err), mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    return false;
  }

  wifi_hotspot_cred_derive(kHotspotKey, mac, gApSsid, password);
  char fp[WIFI_HOTSPOT_KEY_FP_SIZE];
  wifi_hotspot_key_fingerprint(kHotspotKey, fp);  // not secret: names the key, as the build prints it
  LOG_INFO(MODULE, "Setup hotspot SSID '%s', factory MAC %02X:%02X:%02X:%02X:%02X:%02X, key fingerprint %s",
           gApSsid, mac[0], mac[1], mac[2], mac[3], mac[4], mac[5], fp);
  // Straight to USB serial, not through the logger: the password must only
  // ever reach the physical serial port (ADR 0020), also if log lines get
  // another sink later (web log buffer, MQTT, flash). Same line format.
  Serial.printf("[INFO] [%s] Setup hotspot password: %s (for the unit label; USB serial only)\n",
                MODULE, password);
  return true;
}

static_assert(sizeof(((wifi_ap_config_t*)0)->ssid) >= WIFI_HOTSPOT_SSID_SIZE - 1u, "AP SSID field too small");
static_assert(sizeof(((wifi_ap_config_t*)0)->password) >= WIFI_HOTSPOT_PASS_SIZE, "AP password field too small");

/* Starts the soft-AP with the derived SSID and password; the AP never beacons
 * with any other config (ISS-020 review). Expects the driver running in STA
 * mode (WiFi.mode(WIFI_STA) in wifi_init).
 *
 * Why not WiFi.mode(WIFI_AP_STA) + WiFi.softAP() (Arduino-ESP32 2.0.17):
 * mode() calls esp_wifi_set_mode() and esp_wifi_start() at once, so the AP
 * starts with the driver's current AP config, and softAP() replaces it only
 * afterwards (milliseconds of beacons). That config is what esp_wifi_init()
 * loaded from NVS (cfg.nvs_enable = CONFIG_ESP32_WIFI_NVS_ENABLED = 1 in every
 * esp32s3 sdkconfig of this core; esp_wifi_set_storage(RAM) only stops later
 * writes): on units flashed before ISS-020 the old shared hotspot
 * ("Xpredict_Gateway"/"ChangeMe123"), on a fresh chip the IDF default, an
 * OPEN "ESP_xxxxxx" AP. esp_wifi_set_config(WIFI_IF_AP) cannot be called
 * before the AP mode is set ("only when specified interface is enabled").
 *
 * Instead the IDF's documented order, with public esp_wifi_* calls only:
 * stop the running driver (it stays initialised; Arduino's netifs and event
 * forwarding, created by WiFi.mode(), stay), set mode AP+STA and the AP
 * config while stopped, start. The stop/start raises STA_STOP / STA_START
 * (Arduino resets its STA status bits, re-applies the sleep setting) and
 * AP_START; no station is connected yet at this point.
 *
 * If the mode or config cannot be set, the mode goes back to STA before the
 * start, so no AP with another config is started. *driverRunning: false if
 * esp_wifi_start() failed (the caller restarts the STA). The fields match
 * Arduino's softAP(ssid, pass) defaults (WiFiAP.cpp wifi_softap_config,
 * channel 1), so the softAP() call after this finds the config equal and does
 * not set it again. The config copy is wiped. */
static esp_err_t wifi_ap_start_derived(const char* password, bool* driverRunning){
  wifi_config_t conf;
  memset(&conf, 0, sizeof(conf));
  const size_t ssidLen = strlen(gApSsid);
  memcpy(conf.ap.ssid, gApSsid, ssidLen);
  conf.ap.ssid_len = (uint8_t)ssidLen;
  memcpy(conf.ap.password, password, strlen(password) + 1u);
  conf.ap.channel = 1;
  conf.ap.authmode = WIFI_AUTH_WPA2_PSK;
  conf.ap.ssid_hidden = 0;
  conf.ap.max_connection = 4;
  conf.ap.beacon_interval = 100;
  conf.ap.pairwise_cipher = WIFI_CIPHER_TYPE_CCMP;
  conf.ap.ftm_responder = false;

  *driverRunning = true;
  esp_err_t err = esp_wifi_stop();
  if(err == ESP_OK){
    err = esp_wifi_set_mode(WIFI_MODE_APSTA);
    if(err == ESP_OK){
      err = esp_wifi_set_config(WIFI_IF_AP, &conf);
    }
    if(err != ESP_OK){
      (void)esp_wifi_set_mode(WIFI_MODE_STA);  // checked by wifi_hotspot_off()
    }
    // Always: Arduino still counts the driver as started.
    esp_err_t startErr = esp_wifi_start();
    if(startErr != ESP_OK){
      *driverRunning = false;
      if(err == ESP_OK) err = startErr;
    }
  }
  wifi_hotspot_wipe(&conf, sizeof(conf));
  return err;
}

/* No hotspot in this boot: makes sure no AP runs (with any config) and the
 * station driver runs. SYS_ERR_FAIL only if the AP cannot be switched off:
 * then the driver is stopped altogether (no Wi-Fi at all is safer than an AP
 * with a config that is not this unit's). */
static sys_status_t wifi_hotspot_off(bool driverRunning){
  gHotspotUp = false;
  gApSsid[0] = '\0';
  wifi_mode_t m = WIFI_MODE_NULL;
  esp_err_t err = esp_wifi_get_mode(&m);
  if(err == ESP_OK && (m & WIFI_MODE_AP) != 0){
    err = esp_wifi_set_mode(WIFI_MODE_STA);  // a running driver stops the AP here
    if(err == ESP_OK) err = esp_wifi_get_mode(&m);
  }
  if(err != ESP_OK || (m & WIFI_MODE_AP) != 0){
    LOG_ERROR(MODULE, "Cannot switch the soft-AP off (%s): Wi-Fi stopped for this boot", esp_err_to_name(err));
    (void)esp_wifi_stop();
    return SYS_ERR_FAIL;
  }
  if(!driverRunning){
    err = esp_wifi_start();
    if(err != ESP_OK){
      LOG_ERROR(MODULE, "Wi-Fi driver restart failed (%s)", esp_err_to_name(err));
      return SYS_ERR_FAIL;
    }
  }
  return SYS_OK;
}

sys_status_t wifi_init(const app_wifi_config_t* cfg){
  if(gWifiState != WIFI_STATE_DEINITIALIZED){
    return SYS_ERR_INVALID_STATE;
  }

  if(cfg == NULL){
    LOG_ERROR(MODULE, "Invalid params");
    return SYS_ERR_INVALID_PARAM;
  }

  LOG_INFO(MODULE ,"Initializing...");

  // Before WiFi.onEvent(): the handlers test the task's run flag (false until start).
  // INVALID_STATE = already initialised by an earlier init attempt that failed later on.
  sys_status_t st = system_task_init(&gTask);
  if(st != SYS_OK && st != SYS_ERR_INVALID_STATE){
    LOG_ERROR(MODULE, "Task init failed (%d)", (int)st);
    return st;
  }
  st = system_task_set_watch(&gTask, WIFI_WATCH_BUDGET_MS);
  if(st != SYS_OK){
    LOG_WARN(MODULE, "Watchdog not set (%d): runs unwatched", (int)st);
  }

  memcpy(&gConfig, cfg, sizeof(app_wifi_config_t));
  gStationDisabled = wifi_fsm_ssid_empty(gConfig.ssid);
  gFsmSettings = wifi_fsm_settings(!gStationDisabled, gConfig.autoReconnect,
                                   gConfig.reconnectTimeoutMs, WIFI_CONNECT_TIMEOUT_MS);
  wifi_fsm_init(&gFsm);

  if(xWifiQueueHandle == NULL){  // kept from an earlier init attempt that failed later on
    xWifiQueueHandle = xQueueCreate(30, sizeof(wifi_msg_t));
  }
  if(xWifiQueueHandle == NULL){
    LOG_ERROR(MODULE, "create queue fail");
    return SYS_ERR_NO_MEMORY;
  }

  char apPass[WIFI_HOTSPOT_PASS_SIZE];
  bool hotspot = wifi_hotspot_prepare(apPass);

  // persistent(false) BEFORE the first mode(): the Wi-Fi storage (RAM or NVS
  // flash) is chosen once, at the driver's first start inside mode(); set
  // afterwards it had no effect and every softAP()/begin() config was written
  // to NVS. The driver starts in STA mode, never AP: an AP started by mode()
  // would beacon with the AP config loaded from NVS or the IDF's open default
  // (see wifi_ap_start_derived).
  WiFi.persistent(false);
  if(!WiFi.mode(WIFI_STA)){
    wifi_hotspot_wipe(apPass, sizeof(apPass));
    LOG_ERROR(MODULE, "Wi-Fi driver start failed");
    return SYS_ERR_FAIL;
  }
  WiFi.setSleep(false);
  WiFi.setAutoReconnect(false);

  if(hotspot){
    bool driverRunning = true;
    const char* failedStep = "";
    esp_err_t err = wifi_ap_start_derived(apPass, &driverRunning);
    if(err != ESP_OK){
      failedStep = "AP start";
    } else {
      IPAddress apIP(192, 168, 4, 1);
      IPAddress apGateway(192, 168, 4, 1);
      IPAddress apSubnet(255, 255, 255, 0);
      if(!WiFi.softAPConfig(apIP, apGateway, apSubnet)){
        failedStep = "softAPConfig";
      } else if(!WiFi.softAP(gApSsid, apPass)){  // config already equal: checks, sets nothing
        failedStep = "softAP";
      }
    }
    wifi_hotspot_wipe(apPass, sizeof(apPass));  // the driver keeps its own copy
    if(failedStep[0] != '\0'){
      // Never leave an AP up that is not this unit's derived one; continue
      // like an unreadable MAC: station only (the portal on the site LAN).
      LOG_ERROR(MODULE, "Setup hotspot failed to start (%s, %s): hotspot off for this boot, station only",
                failedStep, err != ESP_OK ? esp_err_to_name(err) : "Arduino WiFi call returned false");
      hotspot = false;
      if(wifi_hotspot_off(driverRunning) != SYS_OK){
        return SYS_ERR_FAIL;
      }
    }
  }
  gHotspotUp = hotspot;

  WiFi.onEvent(wifiEventHandler);

  gWifiState = WIFI_STATE_INITIALIZED;
  LOG_INFO(MODULE ,"Initialize success");
  return SYS_OK;
}

sys_status_t wifi_start(){
  if(gWifiState != WIFI_STATE_INITIALIZED && gWifiState != WIFI_STATE_STOPPED){
    LOG_ERROR(MODULE, "Invalid state");
    return SYS_ERR_INVALID_STATE;
  }

  // Only with no task alive (phase IDLE) may the queue and the state machine be
  // reset; start/stop have one caller at a time, so the phase cannot change before
  // system_task_start().
  if(system_task_phase(&gTask) != SYSTEM_TASK_PHASE_IDLE){
    LOG_WARN(MODULE, "Previous task still stopping, start refused");
    return SYS_ERR_INVALID_STATE;
  }

  LOG_INFO(MODULE ,"Starting...");
  // Drop events from before the last stop (a stale DISCONNECTED would be
  // applied to the new session). The handler posts nothing now (run flag
  // false), so the queue stays empty until the START below.
  xQueueReset(xWifiQueueHandle);
  wifi_fsm_init(&gFsm);
  portENTER_CRITICAL(&gWifiStateMux);
  bool wasUp = wifi_link_reset(&gLink);  // IDLE, not up; the counter is kept
  portEXIT_CRITICAL(&gWifiStateMux);
  if(wasUp){
    // Every task exit runs the STOP step (NETWORK_DOWN), so this means a lost
    // pairing; the reset makes the level match the new FSM (nothing announced).
    LOG_WARN(MODULE, "Network still marked up at start; cleared");
  }

  // START before the task exists: if either step fails nothing is running, the
  // state stays INITIALIZED/STOPPED and start can be retried (the queue is reset
  // again then). With an empty SSID the task logs once and stays IDLE.
  wifi_msg_t wifi_start_msg = {};
  wifi_start_msg.event = WIFI_FSM_EV_START;
  if(xQueueSend(xWifiQueueHandle, &wifi_start_msg, 0) != pdPASS ){
    LOG_ERROR(MODULE, "message post into queue fail");
    return SYS_ERR_FAIL;
  }

  // Refused (INVALID_STATE) while a previous task is still alive or stopping.
  sys_status_t st = system_task_start(&gTask, wifiFSTMTask, "wifi", 4096, 5, 1, NULL);
  if(st != SYS_OK){
    LOG_ERROR(MODULE, "Failed to start task (%d)", (int)st);
    return st;
  }

  gWifiState = WIFI_STATE_RUNNING;
  return SYS_OK;
}

sys_status_t wifi_stop(void){
  if(gWifiState == WIFI_STATE_INITIALIZED || gWifiState == WIFI_STATE_STOPPED){
    return SYS_OK;  // nothing running: stop is idempotent
  }
  if(gWifiState != WIFI_STATE_RUNNING){
    LOG_ERROR(MODULE, "Invalid state");
    return SYS_ERR_INVALID_STATE;
  }

  LOG_INFO(MODULE, "Stopping...");
  // The task posts the pairing NETWORK_DOWN, disconnects the STA and sets the
  // connection state IDLE before it exits (wifi_task_cleanup).
  sys_status_t st = system_task_stop(&gTask, WIFI_STOP_TIMEOUT_MS);
  if(st != SYS_OK){
    // State stays RUNNING (task still stopping, start refused): call stop() again.
    LOG_ERROR(MODULE, "Stop failed (%d), retry stop", (int)st);
    return st;
  }

  gWifiState = WIFI_STATE_STOPPED;
  LOG_INFO(MODULE, "Stopped");
  return SYS_OK;
}
