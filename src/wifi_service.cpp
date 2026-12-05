#include "wifi_service.h"
#include "logger.h"
#include "system_events.h"
#include "event_service.h"
#include <esp_err.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/queue.h"

#include "system_task.h"
#include "system_watch.h"

#define MODULE "WIFI"

/* Event queue receive timeout of the task loop: how long a stop request can go
 * unnoticed while no event arrives (stop() cannot wake a queue receive). A
 * wake-up message posted by stop() was not used: it can be lost when the event
 * handler has filled the queue, so the timeout would be needed anyway. */
#define WIFI_RX_TIMEOUT_MS 1000u

/* event_post() blocks up to this long when the default event loop queue is full
 * (eventPostTicksPeriod in event_service.cpp). */
#define WIFI_EVENT_POST_WAIT_MS 500u

/* xTimerStop() block time in the task's cleanup (timer command queue full). */
#define WIFI_TIMER_CMD_WAIT_MS 100u

/* Allowance for one WiFi.begin() or WiFi.disconnect(true) (Arduino-ESP32 2.0.17):
 * a mode change (esp_wifi_set_mode AP <-> AP+STA; the soft-AP stays up), a few
 * esp_wifi_* requests served by the Wi-Fi driver task and one DHCP client
 * start/stop through the lwIP thread. None of them waits for the connection
 * (no waitForConnectResult); normally milliseconds. Estimate, not measured. */
#define WIFI_DRIVER_CALL_MS 2000u

/* One log line: a logger mutex wait plus one blocked USB-CDC write (both
 * LOGGER_LOCK_TIMEOUT_MS = 100 ms, as counted in acquisition.cpp). */
#define WIFI_LOG_LINE_MS (2u * LOGGER_LOCK_TIMEOUT_MS)

/* Longest wifi_handle_msg() (one queued event): one WiFi.begin() plus its
 * "Connecting..."/"Reconnecting..." line (START, RETRY_TIMEOUT) = 2.2 s. The
 * other paths do less: at most one event_post() plus 4 lines (GOT_IP:
 * event_post's own error line + 3 INFO lines = 1.3 s); timer resets do not
 * block (0 ticks). */
#define WIFI_HANDLER_GAP_MS (WIFI_DRIVER_CALL_MS + 1u * WIFI_LOG_LINE_MS)

static_assert(WIFI_HANDLER_GAP_MS >= WIFI_EVENT_POST_WAIT_MS + 4u * WIFI_LOG_LINE_MS,
              "the handler gap must also cover the GOT_IP path (event_post + 4 lines)");

/* wifi_task_cleanup(): event_post(NETWORK_DOWN) + xTimerStop() +
 * WiFi.disconnect(true) + 4 log lines (event_post's own error line, then the
 * three cleanup WARNs) = 0.5 + 0.1 + 2 + 0.8 = 3.4 s. */
#define WIFI_CLEANUP_GAP_MS (WIFI_EVENT_POST_WAIT_MS + WIFI_TIMER_CMD_WAIT_MS + WIFI_DRIVER_CALL_MS + \
                             4u * WIFI_LOG_LINE_MS)

/* Longest legitimate gap between two system_task_should_run(&gTask) calls. The
 * loop beats before and after every 1 s receive (should_run() beats also when
 * it returns false), so a gap is one wifi_handle_msg() or wifi_task_cleanup();
 * the cleanup is the longer one (3.4 s). */
#define WIFI_LONGEST_GAP_MS WIFI_CLEANUP_GAP_MS

static_assert(WIFI_LONGEST_GAP_MS >= WIFI_HANDLER_GAP_MS && WIFI_LONGEST_GAP_MS >= WIFI_RX_TIMEOUT_MS,
              "WIFI_LONGEST_GAP_MS must be the longest gap between beats");

/* Scheduling allowance on a busy core 1 (as in acquisition.cpp). */
#define WIFI_STOP_SCHED_MARGIN_MS 1000u

/* Bound for wifi_stop(). After the stop request the task finishes what it is
 * blocked in: the 1 s receive (WIFI_RX_TIMEOUT_MS) or one handler
 * (WIFI_HANDLER_GAP_MS, 2.2 s). A receive that returns an event is followed by
 * a run flag check, so both cannot follow one request; both are counted anyway
 * (simple, conservative). Then wifi_task_cleanup() (WIFI_CLEANUP_GAP_MS, 3.4 s)
 * and the exit, which logs nothing (system_task_exit() does not log). Plus 1 s
 * scheduling: 1 + 2.2 + 3.4 + 1 = 7.6 s. Not covered: a log line blocked on a
 * full USB-CDC buffer for longer than the HWCDC tx timeout (ISS-024), or a
 * driver call slower than WIFI_DRIVER_CALL_MS; stop() then returns
 * SYS_ERR_TIMEOUT and can be called again. */
#define WIFI_STOP_TIMEOUT_MS (WIFI_RX_TIMEOUT_MS + WIFI_HANDLER_GAP_MS + WIFI_CLEANUP_GAP_MS + \
                              WIFI_STOP_SCHED_MARGIN_MS)

static_assert(WIFI_STOP_TIMEOUT_MS > WIFI_RX_TIMEOUT_MS + WIFI_HANDLER_GAP_MS + WIFI_CLEANUP_GAP_MS,
              "wifi stop timeout must cover a receive or handler plus the cleanup");
static_assert(WIFI_STOP_TIMEOUT_MS <= SYSTEM_TASK_MAX_STOP_TIMEOUT_MS,
              "system_task_stop clamps longer timeouts");

/* Software watchdog (ISS-005): 15 s, over 4x the longest gap (3.4 s; normally
 * well under 1 s) and above the stop bound (7.6 s). Restarts on a Wi-Fi driver, lwIP
 * or event loop call that never returns, or a loop that stops checking the run
 * flag. Covers the wifi task only: the event handler and the retry timer run
 * on other tasks, and the soft-AP and portal do not depend on this task. */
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

// Internal queue message ids. 170..175 (network range); were 100..105 (logger range).
typedef enum {
  WIFI_EVT_START = 170,
  WIFI_EVT_STA_CONNECTED = 171,
  WIFI_EVT_GOT_IP = 172,
  WIFI_EVT_LOST_IP = 173,
  WIFI_EVT_DISCONNECTED = 174,
  WIFI_EVT_RETRY_TIMEOUT = 175
} connection_event_t;

typedef struct {
  connection_event_t event;
  WiFiEventInfo_t info;
} wifi_msg_t;

static const char* apSSID = "Xpredict_Gateway";
// Placeholder: set a unique password per deployment before flashing (min 8 chars for WPA2).
static const char* apPass = "ChangeMe123";

static app_wifi_config_t gConfig;

static QueueHandle_t xWifiQueueHandle = NULL;
static system_task_t gTask;
static TimerHandle_t xStaReconnectTimer = NULL;

static connection_state_t wConnectionState = WIFI_CONNECTION_STATE_IDLE;
static wifi_state_t gWifiState = WIFI_STATE_DEINITIALIZED;

// Spinlock to protect cross-task queries (e.g., from system_service)
static portMUX_TYPE gWifiStateMux = portMUX_INITIALIZER_UNLOCKED;

// --- Thread Safe State Management ---
connection_state_t wifi_get_connection_state(void){
  connection_state_t stateCopy;
  portENTER_CRITICAL(&gWifiStateMux);
  stateCopy = wConnectionState;
  portEXIT_CRITICAL(&gWifiStateMux);
  return stateCopy;
}

static void wifi_set_connection_state(connection_state_t newState){
  portENTER_CRITICAL(&gWifiStateMux);
  wConnectionState = newState;
  portEXIT_CRITICAL(&gWifiStateMux);
}


void vStaReconnectTimerCB(TimerHandle_t pxTimer){
  // Timer daemon task. A timeout that fires after a stop (the task stops the timer
  // on exit, but a callback may already be running) is dropped: nobody drains the
  // queue then. One that slips in during the stop is cleared by wifi_start().
  if(!system_task_should_run(&gTask)) return;

  wifi_msg_t wifi_reconnect_msg = {};
  wifi_reconnect_msg.event = WIFI_EVT_RETRY_TIMEOUT;

  if(xQueueSend(xWifiQueueHandle, &wifi_reconnect_msg, 0) != pdPASS ){
    LOG_ERROR(MODULE ,"message post into queue fail");
    return;
  }
}

bool wifi_is_connected(){
  return WiFi.isConnected();
}

/**
 * @file wifi_service.cpp
 * @brief Wi-Fi Connection Manager using an Event-Driven State Machine.
 * 
 * Runs as a dedicated FreeRTOS task handling station-mode connection,
 * IP acquisition, and automatic reconnection. Feeds back connection 
 * status updates directly to the application event loop.
 */
/**
 * @brief Wi-Fi Connection Finite State Machine (FSM) Task.
 * 
 * Waits on an event message queue (xWifiQueueHandle, WIFI_RX_TIMEOUT_MS at a time so
 * that wifi_stop() is noticed). When an event occurs,
 * it performs state-specific transition logic:
 * - IDLE: Connects using WiFi.begin() on WIFI_EVT_START.
 * - CONNECTING: Transitions to CONNECTED on STA_CONNECTED. Starts retry timer on disconnect.
 * - CONNECTED: Transitions to GOT_IP on IP acquisition. Stops retry timer.
 * - GOT_IP: Fires APP_EVENT_NETWORK_UP. Transitions back on disconnect or lost IP.
 * - RETRY_WAIT: Evaluates connection state on retry timeout, either reclaiming 
 *   connection or re-triggering WiFi.begin() and returning to CONNECTING.
 */

// One FSM step for one queued event. Runs on the wifi task only (the only caller
// of WiFi.begin() and the only writer of the connection state while it runs).
static void wifi_handle_msg(const wifi_msg_t& rx_wifi_msg_buff){
    switch(wifi_get_connection_state()){ // Thread-safe read
      case(WIFI_CONNECTION_STATE_IDLE):
        if(rx_wifi_msg_buff.event == WIFI_EVT_START){
          LOG_INFO(MODULE, "Connecting...");
          WiFi.begin(gConfig.ssid, gConfig.password);
          wifi_set_connection_state(WIFI_CONNECTION_STATE_CONNECTING);
        }
        else{
          LOG_ERROR(MODULE, "Unhandled Event");
        }
        break;
      case(WIFI_CONNECTION_STATE_CONNECTING):
        if(rx_wifi_msg_buff.event == WIFI_EVT_STA_CONNECTED){
          LOG_INFO(MODULE ,"STA connected to AP: %s on channel: %d", WiFi.SSID().c_str(), WiFi.channel());
          wifi_set_connection_state(WIFI_CONNECTION_STATE_CONNECTED);
        }
        else if(rx_wifi_msg_buff.event == WIFI_EVT_DISCONNECTED){
          LOG_WARN(MODULE, "STA disconnected from AP, Reason: %s", WiFi.disconnectReasonName((wifi_err_reason_t)rx_wifi_msg_buff.info.wifi_sta_disconnected.reason));
          if(gConfig.autoReconnect){
            if(xTimerReset(xStaReconnectTimer, 0) != pdPASS){
              LOG_ERROR(MODULE, "STA reconnect start fail");
              break;
            }
            LOG_INFO(MODULE ,"STA reconnect start success, %d sec", gConfig.reconnectTimeoutMs/1000);
            wifi_set_connection_state(WIFI_CONNECTION_STATE_RETRY_WAIT);
          }
        }
        else{
          LOG_ERROR(MODULE, "Unhandled Event");
        }
        break;
      case(WIFI_CONNECTION_STATE_CONNECTED):
        if(rx_wifi_msg_buff.event == WIFI_EVT_DISCONNECTED){
          LOG_WARN(MODULE, "STA disconnected from AP, Reason: %s", WiFi.disconnectReasonName((wifi_err_reason_t)rx_wifi_msg_buff.info.wifi_sta_disconnected.reason));
          if(gConfig.autoReconnect){
            if(xTimerReset(xStaReconnectTimer, 0) != pdPASS){
              LOG_ERROR(MODULE, "STA reconnect start fail");
              break;
            }
            LOG_INFO(MODULE ,"STA reconnect start success, %d sec", gConfig.reconnectTimeoutMs/1000);
            wifi_set_connection_state(WIFI_CONNECTION_STATE_RETRY_WAIT);
          }
        }
        else if(rx_wifi_msg_buff.event == WIFI_EVT_GOT_IP){
          event_post(APP_EVENTS, APP_EVENT_NETWORK_UP, NULL, 0);
          LOG_INFO(MODULE ,"STA got IP: %s", WiFi.localIP().toString().c_str());
          LOG_INFO(MODULE ,"STA got Gateway: %s", WiFi.gatewayIP().toString().c_str());
          LOG_INFO(MODULE ,"STA got DNS: %s", WiFi.dnsIP().toString().c_str());
          wifi_set_connection_state(WIFI_CONNECTION_STATE_GOT_IP);
        }
        else{
          LOG_ERROR(MODULE, "Unhandled Event");
        }
        break;
      case(WIFI_CONNECTION_STATE_RETRY_WAIT):
        if(rx_wifi_msg_buff.event == WIFI_EVT_STA_CONNECTED){
          if(xTimerIsTimerActive(xStaReconnectTimer) != pdFALSE){
            if(xTimerStop(xStaReconnectTimer, 0) != pdPASS){
              LOG_ERROR(MODULE ,"STA reconnect stop fail");
              break;
            }
          }
          wifi_set_connection_state(WIFI_CONNECTION_STATE_CONNECTED);
        }
        else if(rx_wifi_msg_buff.event == WIFI_EVT_RETRY_TIMEOUT){
          if(wifi_is_connected()){
            LOG_INFO(MODULE ,"Already connected, ignore reconnect timeout");
            wifi_set_connection_state(WIFI_CONNECTION_STATE_CONNECTED);
            break;
          }
          LOG_INFO(MODULE ,"Reconnecting...");
          WiFi.begin(gConfig.ssid, gConfig.password);
          wifi_set_connection_state(WIFI_CONNECTION_STATE_CONNECTING);
        }
        else if(rx_wifi_msg_buff.event == WIFI_EVT_DISCONNECTED){
          if(xTimerReset(xStaReconnectTimer, 0) != pdPASS){
            LOG_ERROR(MODULE, "STA reconnect start fail");
            break;
          }
          LOG_INFO(MODULE ,"STA reconnect start success, %d sec", gConfig.reconnectTimeoutMs/1000);
          wifi_set_connection_state(WIFI_CONNECTION_STATE_RETRY_WAIT);
        }
        else if(rx_wifi_msg_buff.event == WIFI_EVT_LOST_IP){
          LOG_WARN(MODULE, "STA lost IP address");
          wifi_set_connection_state(WIFI_CONNECTION_STATE_RETRY_WAIT);
        }
        else{
          LOG_ERROR(MODULE, "Unhandled Event");
        }
        break;
      case(WIFI_CONNECTION_STATE_GOT_IP):
        if(rx_wifi_msg_buff.event == WIFI_EVT_LOST_IP){
          event_post(APP_EVENTS, APP_EVENT_NETWORK_DOWN, NULL, 0);
          LOG_WARN(MODULE, "STA lost IP address");
          wifi_set_connection_state(WIFI_CONNECTION_STATE_CONNECTED);
        }
        else if(rx_wifi_msg_buff.event == WIFI_EVT_DISCONNECTED){
          event_post(APP_EVENTS, APP_EVENT_NETWORK_DOWN, NULL, 0);
          LOG_WARN(MODULE ,"STA disconnected from AP, Reason: %s", WiFi.disconnectReasonName((wifi_err_reason_t)rx_wifi_msg_buff.info.wifi_sta_disconnected.reason));
          if(gConfig.autoReconnect){
            if(xTimerReset(xStaReconnectTimer, 0) != pdPASS){
              LOG_ERROR(MODULE, "STA reconnect start fail");
              break;
            }
            LOG_INFO(MODULE ,"STA reconnect start success, %d sec", gConfig.reconnectTimeoutMs/1000);
            wifi_set_connection_state(WIFI_CONNECTION_STATE_RETRY_WAIT);
          }
        }
        else{
          LOG_ERROR(MODULE, "Unhandled Event");
        }
        break;
      default: LOG_ERROR(MODULE, "Unhandled state");
    }
}

// Cleanup when the task leaves its loop (stop requested). Done here, not in
// wifi_stop(): this task is the only one that calls WiFi.begin() and restarts the
// reconnect timer, so after its last loop iteration nothing can undo the cleanup,
// and it also happens when wifi_stop() timed out and the task finishes later.
static void wifi_task_cleanup(void){
  if(wifi_get_connection_state() == WIFI_CONNECTION_STATE_GOT_IP){
    // The STA_DISCONNECTED/LOST_IP that WiFi.disconnect() raises is no longer
    // handled (the event handler drops events while stopping): pair the earlier
    // NETWORK_UP here so MQTT is stopped like on any other link loss.
    if(event_post(APP_EVENTS, APP_EVENT_NETWORK_DOWN, NULL, 0) != SYS_OK){
      LOG_WARN(MODULE, "NETWORK_DOWN post fail");
    }
  }

  // A callback already in flight is dropped by its run-flag check.
  if(xTimerStop(xStaReconnectTimer, pdMS_TO_TICKS(WIFI_TIMER_CMD_WAIT_MS)) != pdPASS){
    LOG_WARN(MODULE, "STA reconnect timer stop fail");
  }

  // Switches the STA off; the soft-AP (setup portal) stays up. WiFi.begin() on the
  // next start enables the STA again.
  if(!WiFi.disconnect(true)){
    LOG_WARN(MODULE, "STA disconnect fail");
  }

  wifi_set_connection_state(WIFI_CONNECTION_STATE_IDLE);
}

// Runs under system_task (ISS-006): tests the task's run flag, never gWifiState,
// which is RUNNING again after a quick stop->start. Each run flag check also beats
// the task's watchdog (WIFI_WATCH_BUDGET_MS).
static void wifiFSTMTask(void *pv){
  wifi_msg_t rx_wifi_msg_buff;
  while(system_task_should_run(&gTask)){
    // Short timeout: wifi_stop() cannot wake a queue receive (WIFI_RX_TIMEOUT_MS).
    if(xQueueReceive(xWifiQueueHandle, &rx_wifi_msg_buff, pdMS_TO_TICKS(WIFI_RX_TIMEOUT_MS)) != pdPASS){
      continue;  // no event; re-check the run flag
    }
    // A stop requested while blocked: do not act (WiFi.begin) on a late event.
    if(!system_task_should_run(&gTask)) break;
    wifi_handle_msg(rx_wifi_msg_buff);
  }

  wifi_task_cleanup();
  // Returning ends the task (system_task_exit), which releases wifi_stop().
}

void wifiEventHandler(WiFiEvent_t event, WiFiEventInfo_t info){
  wifi_msg_t tx_wifi_msg_buff = {};
  switch(event){
    // STA Events
    case ARDUINO_EVENT_WIFI_STA_CONNECTED:
      tx_wifi_msg_buff.event = WIFI_EVT_STA_CONNECTED;
      break;
    case ARDUINO_EVENT_WIFI_STA_GOT_IP:
      tx_wifi_msg_buff.event = WIFI_EVT_GOT_IP;
      break;
    case ARDUINO_EVENT_WIFI_STA_DISCONNECTED:
      tx_wifi_msg_buff.event = WIFI_EVT_DISCONNECTED;
      tx_wifi_msg_buff.info = info;
      break;
    case ARDUINO_EVENT_WIFI_STA_LOST_IP:
      tx_wifi_msg_buff.event = WIFI_EVT_LOST_IP;
      break;
      
    // AP Events
    case ARDUINO_EVENT_WIFI_AP_START:
      LOG_INFO(MODULE, "SoftAP Started (SSID: %s, IP: %s)", apSSID, WiFi.softAPIP().toString().c_str());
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

  if(xQueueSend(xWifiQueueHandle, &tx_wifi_msg_buff, 0) != pdPASS ){
    LOG_ERROR(MODULE, "message post into queue fail");
    return;
  }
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

  xStaReconnectTimer = xTimerCreate("STA_RECONNECT_TIMER", pdMS_TO_TICKS(gConfig.reconnectTimeoutMs), pdFALSE, NULL, vStaReconnectTimerCB);
  if(xStaReconnectTimer == NULL){
    LOG_ERROR(MODULE, "create STA reconnect timer fail");
    return SYS_ERR_NO_MEMORY;
  }

  xWifiQueueHandle = xQueueCreate(30, sizeof(wifi_msg_t));
  if(xWifiQueueHandle == NULL){
    LOG_ERROR(MODULE, "create queue fail");
    return SYS_ERR_NO_MEMORY;
  }

  WiFi.mode(WIFI_AP_STA);
  WiFi.persistent(false);
  WiFi.setSleep(false);
  WiFi.setAutoReconnect(false);

  IPAddress apIP(192, 168, 4, 1);
  IPAddress apGateway(192, 168, 4, 1);
  IPAddress apSubnet(255, 255, 255, 0);
  WiFi.softAPConfig(apIP, apGateway, apSubnet);

  if (!WiFi.softAP(apSSID, apPass)) {
    LOG_ERROR(MODULE, "SoftAP startup failed!");
    return SYS_ERR_FAIL;
  }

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

  // Only with no task alive (phase IDLE) may the queue and the connection state be
  // reset; start/stop have one caller at a time, so the phase cannot change before
  // system_task_start().
  if(system_task_phase(&gTask) != SYSTEM_TASK_PHASE_IDLE){
    LOG_WARN(MODULE, "Previous task still stopping, start refused");
    return SYS_ERR_INVALID_STATE;
  }

  LOG_INFO(MODULE ,"Starting...");
  // Drop events from before the last stop (a stale DISCONNECTED or RETRY_TIMEOUT
  // would be applied to the new session). The handlers post nothing now (run flag
  // false), so the queue stays empty until the START below.
  xQueueReset(xWifiQueueHandle);
  wifi_set_connection_state(WIFI_CONNECTION_STATE_IDLE);

  // START before the task exists: if either step fails nothing is running, the
  // state stays INITIALIZED/STOPPED and start can be retried (the queue is reset
  // again then).
  wifi_msg_t wifi_start_msg = {};
  wifi_start_msg.event = WIFI_EVT_START;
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
  // The task disconnects the STA, stops the reconnect timer and sets the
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