#include "wifi_fsm.h"

#include <stddef.h>

/* Transition table and rules: see include/wifi_fsm.h. */

static uint32_t clamp_delay(uint32_t ms) {
  return ms > WIFI_FSM_MAX_DELAY_MS ? WIFI_FSM_MAX_DELAY_MS : ms;
}

static void set_deadline(wifi_fsm_t* f, wifi_deadline_kind_t kind, uint32_t now, uint32_t delayMs) {
  f->deadlineKind = kind;
  f->deadlineMs = now + clamp_delay(delayMs);
}

static void clear_deadline(wifi_fsm_t* f) {
  f->deadlineKind = WIFI_DEADLINE_NONE;
  f->deadlineMs = 0;
}

static wifi_fsm_out_t out(uint8_t actions, wifi_fsm_log_t log) {
  wifi_fsm_out_t o;
  o.actions = actions;
  o.log = log;
  return o;
}

/* Enter CONNECTING after asking for a WiFi.begin(). */
static wifi_fsm_out_t begin_attempt(wifi_fsm_t* f, const wifi_fsm_settings_t* s, uint32_t now,
                                    wifi_fsm_log_t log) {
  f->state = WIFI_CONNECTION_STATE_CONNECTING;
  set_deadline(f, WIFI_DEADLINE_CONNECT, now, s->connectTimeoutMs);
  return out(WIFI_ACT_BEGIN, log);
}

/* The attempt or the link failed: retry later (auto-reconnect on) or give up.
 * actions: what the caller already decided (POST_DOWN, DISCONNECT). */
static wifi_fsm_out_t fail(wifi_fsm_t* f, const wifi_fsm_settings_t* s, uint32_t now,
                           uint8_t actions, wifi_fsm_log_t logRetry, wifi_fsm_log_t logGiveUp) {
  if (s->autoReconnect) {
    f->state = WIFI_CONNECTION_STATE_RETRY_WAIT;
    set_deadline(f, WIFI_DEADLINE_RETRY, now, s->retryMs);
    return out(actions, logRetry);
  }
  f->state = WIFI_CONNECTION_STATE_IDLE;
  clear_deadline(f);
  return out(actions, logGiveUp);
}

/* Leaving GOT_IP: DOWN only if UP was announced. */
static uint8_t take_down(wifi_fsm_t* f) {
  if (!f->upAnnounced) return 0;
  f->upAnnounced = false;
  return WIFI_ACT_POST_DOWN;
}

static wifi_fsm_out_t got_ip(wifi_fsm_t* f, wifi_fsm_log_t log) {
  uint8_t actions = 0;
  if (!f->upAnnounced) {
    f->upAnnounced = true;
    actions = WIFI_ACT_POST_UP;
  }
  f->state = WIFI_CONNECTION_STATE_GOT_IP;
  f->beginFailures = 0;
  f->linkBadChecks = 0;
  clear_deadline(f);
  return out(actions, log);
}

/* Enter CONNECTED (associated, waiting for an IP). Owner decision (ISS-044
 * review): with auto-reconnect off the station waits for DHCP indefinitely
 * (no time limit: a disconnect would never be undone); with it on, the
 * connect time limit applies. */
static void enter_connected(wifi_fsm_t* f, const wifi_fsm_settings_t* s, uint32_t now) {
  f->state = WIFI_CONNECTION_STATE_CONNECTED;
  f->linkBadChecks = 0;  /* the link check counts per state */
  if (s->autoReconnect) {
    set_deadline(f, WIFI_DEADLINE_CONNECT, now, s->connectTimeoutMs);
  } else {
    clear_deadline(f);
  }
}

static wifi_fsm_out_t associated(wifi_fsm_t* f, const wifi_fsm_settings_t* s, uint32_t now) {
  enter_connected(f, s, now);
  return out(0, WIFI_LOG_ASSOCIATED);
}

static bool valid_state(connection_state_t st) {
  switch (st) {
    case WIFI_CONNECTION_STATE_IDLE:
    case WIFI_CONNECTION_STATE_CONNECTING:
    case WIFI_CONNECTION_STATE_CONNECTED:
    case WIFI_CONNECTION_STATE_RETRY_WAIT:
    case WIFI_CONNECTION_STATE_GOT_IP:
      return true;
  }
  return false;
}

/* The deadline each state waits for. */
static wifi_deadline_kind_t expected_deadline(connection_state_t st, const wifi_fsm_settings_t* s) {
  if (st == WIFI_CONNECTION_STATE_CONNECTING) return WIFI_DEADLINE_CONNECT;
  if (st == WIFI_CONNECTION_STATE_CONNECTED) {
    return s->autoReconnect ? WIFI_DEADLINE_CONNECT : WIFI_DEADLINE_NONE;
  }
  if (st == WIFI_CONNECTION_STATE_RETRY_WAIT) return WIFI_DEADLINE_RETRY;
  return WIFI_DEADLINE_NONE;
}

/* Inconsistent state (only through corrupted memory): end whatever the STA
 * does and continue like after any failure, so auto-reconnect on retries
 * instead of waiting forever. */
static wifi_fsm_out_t recover(wifi_fsm_t* f, const wifi_fsm_settings_t* s, uint32_t now) {
  uint8_t actions = (uint8_t)(take_down(f) | WIFI_ACT_DISCONNECT);
  return fail(f, s, now, actions, WIFI_LOG_RECOVERED, WIFI_LOG_RECOVERED);
}

static wifi_fsm_out_t tick(wifi_fsm_t* f, const wifi_fsm_settings_t* s, uint32_t now) {
  if (!valid_state(f->state)) return recover(f, s, now);

  wifi_deadline_kind_t want = expected_deadline(f->state, s);
  if (f->deadlineKind != want) {
    if (want == WIFI_DEADLINE_NONE) {  /* stray deadline in IDLE / GOT_IP / CONNECTED (off): nothing waits for it */
      clear_deadline(f);
      return out(0, WIFI_LOG_NONE);
    }
    return recover(f, s, now);         /* a waiting state without its deadline */
  }
  if (!wifi_fsm_deadline_due(f, now)) return out(0, WIFI_LOG_NONE);

  if (f->state == WIFI_CONNECTION_STATE_RETRY_WAIT) {
    return begin_attempt(f, s, now,
                         f->beginFailures > 0 ? WIFI_LOG_RECONNECTING_QUIET : WIFI_LOG_RECONNECTING);
  }
  /* CONNECTING, CONNECTED (auto-reconnect on only): connect time limit. */
  return fail(f, s, now, WIFI_ACT_DISCONNECT, WIFI_LOG_TIMEOUT_RETRY, WIFI_LOG_TIMEOUT_GIVE_UP);
}

static wifi_fsm_out_t begin_failed(wifi_fsm_t* f, const wifi_fsm_settings_t* s, uint32_t now) {
  f->beginFailures++;
  bool report = f->beginFailures == 1u ||
                (uint32_t)(now - f->beginFailLogMs) >= WIFI_FSM_BEGIN_FAIL_LOG_MS;
  if (report) f->beginFailLogMs = now;
  return fail(f, s, now, 0, report ? WIFI_LOG_BEGIN_FAILED_RETRY : WIFI_LOG_BEGIN_FAILED_QUIET,
              WIFI_LOG_BEGIN_FAILED_GIVE_UP);
}

void wifi_fsm_init(wifi_fsm_t* f) {
  if (f == NULL) return;
  f->state = WIFI_CONNECTION_STATE_IDLE;
  f->upAnnounced = false;
  f->beginFailures = 0;
  f->beginFailLogMs = 0;
  f->linkBadChecks = 0;
  clear_deadline(f);
}

wifi_fsm_event_t wifi_fsm_link_check(wifi_fsm_t* f, bool associated, bool hasIp) {
  if (f == NULL) return WIFI_FSM_EV_TICK;
  bool bad;
  if (f->state == WIFI_CONNECTION_STATE_GOT_IP) {
    bad = !(associated && hasIp);
  } else if (f->state == WIFI_CONNECTION_STATE_CONNECTED) {
    bad = !associated;  /* associated without an IP is CONNECTED's normal wait */
  } else {
    bad = false;
  }
  if (!bad) {
    f->linkBadChecks = 0;
    return WIFI_FSM_EV_TICK;
  }
  if (++f->linkBadChecks < WIFI_FSM_LINK_CHECKS) return WIFI_FSM_EV_TICK;
  f->linkBadChecks = 0;
  return associated ? WIFI_FSM_EV_LOST_IP : WIFI_FSM_EV_DISCONNECTED;
}

wifi_begin_decision_t wifi_fsm_begin_result(int ret, int statusBefore, bool associated, bool hasIp,
                                            uint32_t passwordLen) {
  wifi_begin_decision_t d;
  d.event = WIFI_FSM_EV_BEGIN_OK;
  d.directConnect = false;
  d.fail = WIFI_BEGIN_FAIL_NONE;

  if (ret == WIFI_FSM_WL_CONNECTED) {
    if (associated && hasIp) {
      d.event = WIFI_FSM_EV_BEGIN_CONNECTED;  /* no GOT_IP event will come for this link */
    } else if (!associated) {
      d.directConnect = true;                 /* stale WL_CONNECTED: begin() did not connect */
    }                                         /* associated, no IP: waiting for DHCP */
    return d;
  }
  if (ret == WIFI_FSM_WL_CONNECT_FAILED && statusBefore != WIFI_FSM_WL_CONNECT_FAILED) {
    d.event = WIFI_FSM_EV_BEGIN_FAILED;
    d.fail = (passwordLen >= 1u && passwordLen < 8u) ? WIFI_BEGIN_FAIL_SHORT_PASSWORD
                                                      : WIFI_BEGIN_FAIL_DRIVER;
  }
  return d;
}

wifi_begin_decision_t wifi_fsm_direct_connect_result(bool ok) {
  wifi_begin_decision_t d;
  d.event = ok ? WIFI_FSM_EV_BEGIN_OK : WIFI_FSM_EV_BEGIN_FAILED;
  d.directConnect = false;
  d.fail = ok ? WIFI_BEGIN_FAIL_NONE : WIFI_BEGIN_FAIL_DIRECT_CONNECT;
  return d;
}

const char* wifi_fsm_begin_fail_text(wifi_begin_fail_t why) {
  switch (why) {
    case WIFI_BEGIN_FAIL_NONE: return "none";
    case WIFI_BEGIN_FAIL_DRIVER: return "driver refused, see the [E] line before";
    case WIFI_BEGIN_FAIL_SHORT_PASSWORD: return "driver refused; the password has fewer than 8 characters";
    case WIFI_BEGIN_FAIL_DIRECT_CONNECT: return "esp_wifi_connect error";
  }
  return "?";
}

bool wifi_fsm_deadline_due(const wifi_fsm_t* f, uint32_t now) {
  if (f == NULL || f->deadlineKind == WIFI_DEADLINE_NONE) return false;
  return (int32_t)(now - f->deadlineMs) >= 0;
}

wifi_fsm_settings_t wifi_fsm_settings(bool ssidSet, bool autoReconnect, uint32_t retryMs,
                                      uint32_t connectTimeoutMs) {
  wifi_fsm_settings_t s;
  s.ssidSet = ssidSet;
  s.autoReconnect = autoReconnect;
  s.retryMs = clamp_delay(retryMs);
  s.connectTimeoutMs = clamp_delay(connectTimeoutMs);
  return s;
}

bool wifi_fsm_ssid_empty(const char* ssid) {
  return ssid == NULL || ssid[0] == '\0';
}

wifi_fsm_out_t wifi_fsm_step(wifi_fsm_t* f, const wifi_fsm_settings_t* s,
                             wifi_fsm_event_t ev, uint32_t now) {
  if (f == NULL || s == NULL) return out(0, WIFI_LOG_NONE);

  if (ev == WIFI_FSM_EV_STOP) {
    uint8_t actions = take_down(f);
    f->state = WIFI_CONNECTION_STATE_IDLE;
    clear_deadline(f);
    return out((uint8_t)(actions | WIFI_ACT_STA_OFF), WIFI_LOG_STOPPED);
  }
  if (ev == WIFI_FSM_EV_TICK) return tick(f, s, now);

  switch (f->state) {
    case WIFI_CONNECTION_STATE_IDLE:
      if (ev == WIFI_FSM_EV_START) {
        if (!s->ssidSet) return out(0, WIFI_LOG_STATION_DISABLED);
        f->beginFailures = 0;
        return begin_attempt(f, s, now, WIFI_LOG_CONNECTING);
      }
      if (!s->ssidSet) break;
      if (ev == WIFI_FSM_EV_STA_CONNECTED) return associated(f, s, now);
      if (ev == WIFI_FSM_EV_GOT_IP) return got_ip(f, WIFI_LOG_GOT_IP);
      break;

    case WIFI_CONNECTION_STATE_CONNECTING:
      switch (ev) {
        case WIFI_FSM_EV_BEGIN_OK:
          f->beginFailures = 0;  /* "in a row" ends */
          return out(0, WIFI_LOG_NONE);
        case WIFI_FSM_EV_BEGIN_CONNECTED:
          return got_ip(f, WIFI_LOG_ALREADY_CONNECTED);
        case WIFI_FSM_EV_BEGIN_FAILED:
          return begin_failed(f, s, now);
        case WIFI_FSM_EV_STA_CONNECTED:
          return associated(f, s, now);
        case WIFI_FSM_EV_GOT_IP:
          return got_ip(f, WIFI_LOG_GOT_IP);
        case WIFI_FSM_EV_DISCONNECTED:
          return fail(f, s, now, 0, WIFI_LOG_DISCONNECTED_RETRY, WIFI_LOG_DISCONNECTED_GIVE_UP);
        default:
          break;
      }
      break;

    case WIFI_CONNECTION_STATE_CONNECTED:
      if (ev == WIFI_FSM_EV_GOT_IP) return got_ip(f, WIFI_LOG_GOT_IP);
      if (ev == WIFI_FSM_EV_DISCONNECTED) {
        return fail(f, s, now, 0, WIFI_LOG_DISCONNECTED_RETRY, WIFI_LOG_DISCONNECTED_GIVE_UP);
      }
      break;

    case WIFI_CONNECTION_STATE_RETRY_WAIT:
      if (ev == WIFI_FSM_EV_STA_CONNECTED) return associated(f, s, now);
      if (ev == WIFI_FSM_EV_GOT_IP) return got_ip(f, WIFI_LOG_GOT_IP);
      if (ev == WIFI_FSM_EV_DISCONNECTED) return out(0, WIFI_LOG_DISCONNECTED_WAITING);
      break;

    case WIFI_CONNECTION_STATE_GOT_IP:
      if (ev == WIFI_FSM_EV_LOST_IP) {
        uint8_t actions = take_down(f);
        enter_connected(f, s, now);
        return out(actions, WIFI_LOG_LOST_IP);
      }
      if (ev == WIFI_FSM_EV_DISCONNECTED) {
        uint8_t actions = take_down(f);
        return fail(f, s, now, actions, WIFI_LOG_DISCONNECTED_RETRY, WIFI_LOG_DISCONNECTED_GIVE_UP);
      }
      break;

    default:
      /* Corrupted state: a pairing DOWN is still owed if UP was announced;
       * then like any failure (retry when auto-reconnect is on). */
      return recover(f, s, now);
  }
  return out(0, WIFI_LOG_IGNORED);
}

const char* wifi_fsm_state_name(connection_state_t st) {
  switch (st) {
    case WIFI_CONNECTION_STATE_IDLE: return "IDLE";
    case WIFI_CONNECTION_STATE_CONNECTING: return "CONNECTING";
    case WIFI_CONNECTION_STATE_CONNECTED: return "CONNECTED";
    case WIFI_CONNECTION_STATE_RETRY_WAIT: return "RETRY_WAIT";
    case WIFI_CONNECTION_STATE_GOT_IP: return "GOT_IP";
  }
  return "?";
}

const char* wifi_fsm_event_name(wifi_fsm_event_t ev) {
  switch (ev) {
    case WIFI_FSM_EV_START: return "START";
    case WIFI_FSM_EV_STA_CONNECTED: return "STA_CONNECTED";
    case WIFI_FSM_EV_GOT_IP: return "GOT_IP";
    case WIFI_FSM_EV_LOST_IP: return "LOST_IP";
    case WIFI_FSM_EV_DISCONNECTED: return "DISCONNECTED";
    case WIFI_FSM_EV_TICK: return "TICK";
    case WIFI_FSM_EV_BEGIN_OK: return "BEGIN_OK";
    case WIFI_FSM_EV_BEGIN_CONNECTED: return "BEGIN_CONNECTED";
    case WIFI_FSM_EV_BEGIN_FAILED: return "BEGIN_FAILED";
    case WIFI_FSM_EV_STOP: return "STOP";
  }
  return "?";
}
