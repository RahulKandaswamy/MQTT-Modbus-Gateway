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
 *   CONNECT  in CONNECTING (always) and in CONNECTED (auto-reconnect on
 *            only): no progress (association, then IP) for
 *            WIFI_CONNECT_TIMEOUT_MS -> DISCONNECT, then as for a disconnect:
 *            RETRY_WAIT (on) or IDLE (off).
 *            Owner decision (ISS-044 review): with auto-reconnect off an
 *            associated station waits for DHCP indefinitely; it leaves
 *            CONNECTED only on GOT_IP or DISCONNECTED (a disconnect it made
 *            itself would never be undone).
 *   RETRY    in RETRY_WAIT: retryMs after the failure -> BEGIN, CONNECTING.
 *   "conn deadline" below = CONNECT deadline in CONNECTING; in CONNECTED only
 *   with auto-reconnect on (none with off).
 *
 * Transitions (state x event -> new state, actions). "UP" / "DOWN" =
 * POST_NETWORK_UP / POST_NETWORK_DOWN, sent only to keep them paired: UP only
 * when none is announced, DOWN only after an UP (upAnnounced). "fail(on|off)"
 * = auto-reconnect on: RETRY_WAIT, deadline now + retryMs; off: IDLE, no
 * deadline, nothing scheduled.
 *
 *   IDLE        START          SSID set: BEGIN, CONNECTING (conn deadline)
 *                              SSID empty: stays IDLE, log STATION_DISABLED
 *               STA_CONNECTED  CONNECTED, conn deadline       (SSID set; see *)
 *               GOT_IP         GOT_IP, UP                     (SSID set; see *)
 *               others         ignored
 *   CONNECTING  BEGIN_OK       stays (begin accepted; events follow)
 *               BEGIN_CONNECTED GOT_IP, UP (begin found a link that already
 *                              has an IP: no GOT_IP event will come)
 *               BEGIN_FAILED   fail(on|off)                   (ISS-044)
 *               STA_CONNECTED  CONNECTED, new conn deadline
 *               GOT_IP         GOT_IP, UP
 *               DISCONNECTED   fail(on|off)
 *               TICK (due)     DISCONNECT, fail(on|off)
 *   CONNECTED   GOT_IP         GOT_IP, UP
 *               DISCONNECTED   fail(on|off)
 *               TICK (due)     on: DISCONNECT, RETRY_WAIT     (DHCP silent)
 *                              off: no deadline, never due: keeps waiting
 *   RETRY_WAIT  TICK (due)     BEGIN, CONNECTING (conn deadline)
 *               STA_CONNECTED  CONNECTED, conn deadline
 *               GOT_IP         GOT_IP, UP                     (ISS-041)
 *               DISCONNECTED   stays, deadline unchanged (a late event of the
 *                              failed attempt must not postpone the retry)
 *   GOT_IP      LOST_IP        DOWN, CONNECTED, conn deadline
 *               DISCONNECTED   DOWN, fail(on|off)             (ISS-041)
 *   any         STOP           DOWN (if announced), STA_OFF, IDLE
 *   any         an event not listed for the state: ignored (log IGNORED)
 *
 * Recovery (cannot happen through wifi_fsm_step, only through corrupted
 * memory; log RECOVERED): a TICK in CONNECTING / RETRY_WAIT / CONNECTED (on)
 * without that state's deadline, and any event but STOP in an unknown state
 * -> DOWN (if announced), DISCONNECT, fail(on|off): with auto-reconnect on the
 * station retries instead of waiting forever. A stray deadline in IDLE,
 * GOT_IP or CONNECTED (off) is dropped (none of them waits for one).
 *
 * Link check (wifi_fsm_link_check, ISS-044 review): STA events can be lost
 * (the adapter's queue is full). In GOT_IP and CONNECTED the adapter reads
 * the link level once per pass; WIFI_FSM_LINK_CHECKS bad readings in a row
 * synthesize the lost event:
 *   GOT_IP     not associated -> DISCONNECTED; associated without an IP ->
 *              LOST_IP (with auto-reconnect off CONNECTED then waits for DHCP)
 *   CONNECTED  not associated -> DISCONNECTED; associated without an IP is
 *              its normal wait, not a lost link (both settings)
 * Needed in CONNECTED because with auto-reconnect off no time limit would end
 * it. Two readings, because a real event still waiting in the queue is
 * handled before the next reading (one event per loop pass).
 *
 * WiFi.begin() result (wifi_fsm_begin_result): see there.
 *
 * Log rate (ISS-044 review): a WiFi.begin() that keeps failing (e.g. a
 * password the driver refuses) is reported on the first failure, then at most
 * once per WIFI_FSM_BEGIN_FAIL_LOG_MS with the count (BEGIN_FAILED_QUIET and
 * RECONNECTING_QUIET in between, for DEBUG).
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
  uint32_t beginFailures;            /* WiFi.begin() failures in a row (reset by BEGIN_OK,
                                        an IP, START) */
  uint32_t beginFailLogMs;           /* when the last begin failure was reported */
  uint32_t linkBadChecks;            /* bad link readings in a row (GOT_IP) */
} wifi_fsm_t;

/* Bad link readings in a row before a lost event is synthesized. */
#define WIFI_FSM_LINK_CHECKS 2u

/* A repeating WiFi.begin() failure is reported at most this often. */
#define WIFI_FSM_BEGIN_FAIL_LOG_MS 60000u

/* Arduino-ESP32 wl_status_t values used by wifi_fsm_begin_result (WiFiType.h;
 * checked by static_asserts in wifi_service.cpp). */
#define WIFI_FSM_WL_CONNECTED 3
#define WIFI_FSM_WL_CONNECT_FAILED 4

/* Why a WiFi.begin() counts as failed (for the log line). */
typedef enum {
  WIFI_BEGIN_FAIL_NONE = 0,
  WIFI_BEGIN_FAIL_DRIVER,          /* WL_CONNECT_FAILED: Arduino's [E] line names it */
  WIFI_BEGIN_FAIL_SHORT_PASSWORD,  /* same, and the password has 1..7 characters */
  WIFI_BEGIN_FAIL_DIRECT_CONNECT   /* our esp_wifi_connect() after a stale WL_CONNECTED */
} wifi_begin_fail_t;

typedef struct {
  wifi_fsm_event_t event;     /* BEGIN_OK / BEGIN_CONNECTED / BEGIN_FAILED */
  bool directConnect;         /* call esp_wifi_connect(), then wifi_fsm_direct_connect_result() */
  wifi_begin_fail_t fail;     /* with BEGIN_FAILED */
} wifi_begin_decision_t;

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
  WIFI_LOG_RECONNECTING_QUIET,    /* same, after a begin failure (DEBUG, see log rate) */
  WIFI_LOG_BEGIN_FAILED_RETRY,    /* WiFi.begin() failed; retry scheduled */
  WIFI_LOG_BEGIN_FAILED_QUIET,    /* same, not reported this time (DEBUG, see log rate) */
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
  WIFI_LOG_RECOVERED,             /* inconsistent state recovered (see Recovery) */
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

/* Link check, once per loop pass (see "Link check"). associated: the driver
 * has an access point (esp_wifi_sta_get_ap_info() == ESP_OK); hasIp: the
 * interface has an IP. Returns the event to feed to wifi_fsm_step():
 * DISCONNECTED or LOST_IP once the level has been bad WIFI_FSM_LINK_CHECKS
 * times in a row in GOT_IP / CONNECTED, else WIFI_FSM_EV_TICK (nothing to
 * do). In the other states it only resets the count. */
wifi_fsm_event_t wifi_fsm_link_check(wifi_fsm_t* f, bool associated, bool hasIp);

/* What a WiFi.begin() returned means (Arduino-ESP32 2.0.17, WiFiSTA.cpp).
 * begin() returns WL_CONNECT_FAILED without raising any STA event when it
 * fails at once; otherwise status(), i.e. the status left by the LAST event:
 *   ret                 statusBefore        level              -> decision
 *   WL_CONNECTED        any                 associated + IP    -> BEGIN_CONNECTED
 *                                           associated, no IP  -> BEGIN_OK (the
 *                                             connect limit covers DHCP)
 *                                           not associated     -> directConnect:
 *     begin() skipped the connect on a stale WL_CONNECTED (Arduino keeps it
 *     after an AUTH_EXPIRE disconnect)
 *   WL_CONNECT_FAILED   WL_CONNECT_FAILED   -                  -> BEGIN_OK:
 *     ambiguous (the previous attempt's auth/assoc failure, or a new failure);
 *     if no event follows, the connect time limit ends the attempt
 *   WL_CONNECT_FAILED   other               -                  -> BEGIN_FAILED
 *     (fail = SHORT_PASSWORD if passwordLen is 1..7, else DRIVER)
 *   anything else       any                 -                  -> BEGIN_OK
 * associated / hasIp are only used with WL_CONNECTED. */
wifi_begin_decision_t wifi_fsm_begin_result(int ret, int statusBefore, bool associated, bool hasIp,
                                            uint32_t passwordLen);

/* After directConnect: esp_wifi_connect() returned ESP_OK (ok) or not. */
wifi_begin_decision_t wifi_fsm_direct_connect_result(bool ok);

/* Text for a wifi_begin_fail_t; never NULL. */
const char* wifi_fsm_begin_fail_text(wifi_begin_fail_t why);

/* true if ssid is NULL or "" (the station is then disabled). */
bool wifi_fsm_ssid_empty(const char* ssid);

/* Short names for logs; never NULL. */
const char* wifi_fsm_state_name(connection_state_t st);
const char* wifi_fsm_event_name(wifi_fsm_event_t ev);

#endif
