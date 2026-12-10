#ifndef WIFI_FSM_H
#define WIFI_FSM_H

/**
 * @file wifi_fsm.h
 * @brief Host-testable Wi-Fi station state machine (ISS-044, ISS-041).
 *
 * No Arduino / FreeRTOS dependencies. src/wifi_service.cpp is the adapter: its
 * task feeds every queued STA event, the result of every WiFi.begin() it was
 * told to call, and a TICK after every queue receive (at least once a second)
 * into wifi_fsm_step(), and applies the returned actions. Only that task calls
 * wifi_fsm_step(); the FSM itself has no locks.
 *
 * States (values 150..154 are reported by /api/system as wifiStateCode):
 *   IDLE        station not trying: not started, stopped, disabled (empty
 *               SSID), or given up because auto-reconnect is off.
 *   CONNECTING  WiFi.begin() was called; waiting for the association.
 *   CONNECTED   associated with the access point; waiting for an IP (DHCP).
 *   RETRY_WAIT  waiting for the retry time (auto-reconnect on only).
 *   GOT_IP      has an IP; NETWORK_UP was announced.
 *
 * Deadlines (checked on TICK, at most one per state, wrap-safe):
 *   CONNECT  in CONNECTING and in CONNECTED: no progress (association, then
 *            IP) for WIFI_CONNECT_TIMEOUT_MS -> DISCONNECT, then as for a
 *            disconnect: RETRY_WAIT (auto-reconnect on) or IDLE (off).
 *   RETRY    in RETRY_WAIT: retryMs after the failure -> BEGIN, CONNECTING.
 *
 * Transitions (state x event -> new state, actions). "UP" / "DOWN" =
 * POST_NETWORK_UP / POST_NETWORK_DOWN, sent only to keep them paired: UP only
 * when none is announced, DOWN only after an UP (upAnnounced). "fail(on|off)"
 * = auto-reconnect on: RETRY_WAIT, deadline now + retryMs; off: IDLE, no
 * deadline, nothing scheduled.
 *
 *   IDLE        START          SSID set: BEGIN, CONNECTING (connect deadline)
 *                              SSID empty: stays IDLE, log STATION_DISABLED
 *               STA_CONNECTED  CONNECTED, connect deadline   (SSID set; see *)
 *               GOT_IP         GOT_IP, UP                     (SSID set; see *)
 *               others         ignored
 *   CONNECTING  BEGIN_OK       stays (begin accepted; events follow)
 *               BEGIN_CONNECTED GOT_IP, UP (begin found a link that already
 *                              has an IP: no GOT_IP event will come)
 *               BEGIN_FAILED   fail(on|off)                   (ISS-044)
 *               STA_CONNECTED  CONNECTED, new connect deadline
 *               GOT_IP         GOT_IP, UP
 *               DISCONNECTED   fail(on|off)
 *               TICK (due)     DISCONNECT, fail(on|off)
 *   CONNECTED   GOT_IP         GOT_IP, UP
 *               DISCONNECTED   fail(on|off)
 *               TICK (due)     DISCONNECT, fail(on|off)       (DHCP silent)
 *   RETRY_WAIT  TICK (due)     BEGIN, CONNECTING (connect deadline)
 *               STA_CONNECTED  CONNECTED, connect deadline
 *               GOT_IP         GOT_IP, UP                     (ISS-041)
 *               DISCONNECTED   stays, deadline unchanged (a late event of the
 *                              failed attempt must not postpone the retry)
 *   GOT_IP      LOST_IP        DOWN, CONNECTED, connect deadline
 *               DISCONNECTED   DOWN, fail(on|off)             (ISS-041)
 *   any         STOP           DOWN (if announced), STA_OFF, IDLE
 *   any         an event not listed for the state: ignored (log IGNORED)
 *
 * (*) Events in IDLE: the adapter drops STA events while its task is not
 * running, so IDLE here means "given up" (auto-reconnect off). Arduino-ESP32
 * still retries once by itself after the first disconnect since boot
 * (WiFiGeneric.cpp, first_connect), and an attempt whose WiFi.begin() was
 * reported failed can still be running; a link that comes up anyway is
 * reported truthfully (CONNECTED / GOT_IP + UP). The FSM itself never calls
 * BEGIN while auto-reconnect is off, except for START.
 *
 * Invariant: upAnnounced == (state == GOT_IP).
 *
 * Time is uint32 milliseconds (millis()) handed in by the caller. A deadline
 * is due when (int32_t)(now - deadline) >= 0, so a millis() wrap is handled;
 * delays are clamped to WIFI_FSM_MAX_DELAY_MS for that.
 */

#include <stdbool.h>
#include <stdint.h>

/* Connection state. Values are unchanged since before ISS-044 (/api/system
 * wifiStateCode, logs). */
typedef enum {
  WIFI_CONNECTION_STATE_IDLE = 150,
  WIFI_CONNECTION_STATE_CONNECTING = 151,
  WIFI_CONNECTION_STATE_CONNECTED = 152,
  WIFI_CONNECTION_STATE_RETRY_WAIT = 153,
  WIFI_CONNECTION_STATE_GOT_IP = 154
} connection_state_t;

/* Owner decision for ISS-044: no association / no IP within 30 s ends the
 * attempt. */
#define WIFI_CONNECT_TIMEOUT_MS 30000u

/* Longest delay a deadline can hold (wrap-safe comparison). Longer retry
 * times are clamped (about 24.8 days). */
#define WIFI_FSM_MAX_DELAY_MS 0x7FFFFFFFu

/* Inputs. 170..179: the wifi internal message range (also the queue message
 * ids in wifi_service.cpp). */
typedef enum {
  WIFI_FSM_EV_START = 170,           /* wifi_start(): first attempt */
  WIFI_FSM_EV_STA_CONNECTED = 171,   /* ARDUINO_EVENT_WIFI_STA_CONNECTED */
  WIFI_FSM_EV_GOT_IP = 172,          /* ARDUINO_EVENT_WIFI_STA_GOT_IP */
  WIFI_FSM_EV_LOST_IP = 173,         /* ARDUINO_EVENT_WIFI_STA_LOST_IP */
  WIFI_FSM_EV_DISCONNECTED = 174,    /* ARDUINO_EVENT_WIFI_STA_DISCONNECTED */
  WIFI_FSM_EV_TICK = 175,            /* time passed; checks the deadline */
  WIFI_FSM_EV_BEGIN_OK = 176,        /* WiFi.begin() accepted the attempt */
  WIFI_FSM_EV_BEGIN_CONNECTED = 177, /* WiFi.begin() found a link with an IP */
  WIFI_FSM_EV_BEGIN_FAILED = 178,    /* WiFi.begin() failed at once (no event follows) */
  WIFI_FSM_EV_STOP = 179             /* the task is leaving (wifi_stop) */
} wifi_fsm_event_t;

typedef enum {
  WIFI_DEADLINE_NONE = 0,
  WIFI_DEADLINE_CONNECT = 1,  /* CONNECTING / CONNECTED: attempt time limit */
  WIFI_DEADLINE_RETRY = 2     /* RETRY_WAIT: next WiFi.begin() */
} wifi_deadline_kind_t;

typedef struct {
  connection_state_t state;
  bool upAnnounced;                  /* NETWORK_UP sent, NETWORK_DOWN not yet */
  wifi_deadline_kind_t deadlineKind;
  uint32_t deadlineMs;               /* valid when deadlineKind != NONE */
  uint32_t beginFailures;            /* WiFi.begin() failures since the last IP */
} wifi_fsm_t;

typedef struct {
  bool ssidSet;              /* false: station disabled (empty SSID) */
  bool autoReconnect;        /* false: never retry after a failure (ADR 0014) */
  uint32_t retryMs;          /* wifi.reconnectTimeoutMs */
  uint32_t connectTimeoutMs; /* WIFI_CONNECT_TIMEOUT_MS */
} wifi_fsm_settings_t;

/* Actions, bit set. The adapter applies them in this order:
 * POST_DOWN, DISCONNECT, STA_OFF, BEGIN (then feeds its result back), POST_UP.
 * No output carries both BEGIN and DISCONNECT/STA_OFF. */
#define WIFI_ACT_POST_DOWN  0x01u  /* event_post(APP_EVENT_NETWORK_DOWN) */
#define WIFI_ACT_DISCONNECT 0x02u  /* abort the STA attempt (STA stays on, AP stays) */
#define WIFI_ACT_STA_OFF    0x04u  /* stop: disconnect and switch the STA off (AP stays) */
#define WIFI_ACT_BEGIN      0x08u  /* WiFi.begin(); feed BEGIN_OK / _CONNECTED / _FAILED */
#define WIFI_ACT_POST_UP    0x10u  /* event_post(APP_EVENT_NETWORK_UP) */

/* What happened, for the adapter's log line (it adds SSID, reason, IP...). */
typedef enum {
  WIFI_LOG_NONE = 0,
  WIFI_LOG_IGNORED,               /* event not applicable in this state (DEBUG) */
  WIFI_LOG_STATION_DISABLED,      /* START with an empty SSID */
  WIFI_LOG_CONNECTING,            /* START: first WiFi.begin() */
  WIFI_LOG_RECONNECTING,          /* retry time reached: WiFi.begin() */
  WIFI_LOG_BEGIN_FAILED_RETRY,    /* WiFi.begin() failed; retry scheduled */
  WIFI_LOG_BEGIN_FAILED_GIVE_UP,  /* WiFi.begin() failed; auto-reconnect off */
  WIFI_LOG_ASSOCIATED,            /* STA_CONNECTED: waiting for an IP */
  WIFI_LOG_GOT_IP,                /* GOT_IP (UP posted unless already announced) */
  WIFI_LOG_ALREADY_CONNECTED,     /* BEGIN_CONNECTED */
  WIFI_LOG_LOST_IP,               /* LOST_IP in GOT_IP: waiting for DHCP again */
  WIFI_LOG_DISCONNECTED_RETRY,    /* link or attempt lost; retry scheduled */
  WIFI_LOG_DISCONNECTED_GIVE_UP,  /* link or attempt lost; auto-reconnect off */
  WIFI_LOG_DISCONNECTED_WAITING,  /* DISCONNECTED in RETRY_WAIT (late event) */
  WIFI_LOG_TIMEOUT_RETRY,         /* connect time limit; retry scheduled */
  WIFI_LOG_TIMEOUT_GIVE_UP,       /* connect time limit; auto-reconnect off */
  WIFI_LOG_STOPPED                /* STOP */
} wifi_fsm_log_t;

typedef struct {
  uint8_t actions;     /* WIFI_ACT_* */
  wifi_fsm_log_t log;
} wifi_fsm_out_t;

/* IDLE, nothing announced, no deadline. */
void wifi_fsm_init(wifi_fsm_t* f);

/* One transition. f and s must not be NULL (returns no actions otherwise).
 * now is used for TICK and for every deadline that is set. */
wifi_fsm_out_t wifi_fsm_step(wifi_fsm_t* f, const wifi_fsm_settings_t* s,
                             wifi_fsm_event_t ev, uint32_t now);

/* true if a deadline is set and due at now. */
bool wifi_fsm_deadline_due(const wifi_fsm_t* f, uint32_t now);

/* Settings with the delays clamped to [0, WIFI_FSM_MAX_DELAY_MS]. */
wifi_fsm_settings_t wifi_fsm_settings(bool ssidSet, bool autoReconnect, uint32_t retryMs,
                                      uint32_t connectTimeoutMs);

/* true if ssid is NULL or "" (the station is then disabled). */
bool wifi_fsm_ssid_empty(const char* ssid);

/* Short names for logs; never NULL. */
const char* wifi_fsm_state_name(connection_state_t st);
const char* wifi_fsm_event_name(wifi_fsm_event_t ev);

#endif
