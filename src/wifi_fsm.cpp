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
  clear_deadline(f);
  return out(actions, log);
}

static wifi_fsm_out_t associated(wifi_fsm_t* f, const wifi_fsm_settings_t* s, uint32_t now) {
  f->state = WIFI_CONNECTION_STATE_CONNECTED;
  set_deadline(f, WIFI_DEADLINE_CONNECT, now, s->connectTimeoutMs);
  return out(0, WIFI_LOG_ASSOCIATED);
}

static wifi_fsm_out_t tick(wifi_fsm_t* f, const wifi_fsm_settings_t* s, uint32_t now) {
  if (!wifi_fsm_deadline_due(f, now)) return out(0, WIFI_LOG_NONE);

  switch (f->state) {
    case WIFI_CONNECTION_STATE_CONNECTING:
    case WIFI_CONNECTION_STATE_CONNECTED:
      if (f->deadlineKind == WIFI_DEADLINE_CONNECT) {
        return fail(f, s, now, WIFI_ACT_DISCONNECT, WIFI_LOG_TIMEOUT_RETRY, WIFI_LOG_TIMEOUT_GIVE_UP);
      }
      break;
    case WIFI_CONNECTION_STATE_RETRY_WAIT:
      if (f->deadlineKind == WIFI_DEADLINE_RETRY) {
        return begin_attempt(f, s, now, WIFI_LOG_RECONNECTING);
      }
      break;
    default:
      break;
  }
  /* A deadline that does not belong to the state (cannot happen through
   * wifi_fsm_step): drop it rather than fire it again every tick. */
  clear_deadline(f);
  return out(0, WIFI_LOG_NONE);
}

void wifi_fsm_init(wifi_fsm_t* f) {
  if (f == NULL) return;
  f->state = WIFI_CONNECTION_STATE_IDLE;
  f->upAnnounced = false;
  f->beginFailures = 0;
  clear_deadline(f);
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
          return out(0, WIFI_LOG_NONE);
        case WIFI_FSM_EV_BEGIN_CONNECTED:
          return got_ip(f, WIFI_LOG_ALREADY_CONNECTED);
        case WIFI_FSM_EV_BEGIN_FAILED:
          f->beginFailures++;
          return fail(f, s, now, 0, WIFI_LOG_BEGIN_FAILED_RETRY, WIFI_LOG_BEGIN_FAILED_GIVE_UP);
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
        f->state = WIFI_CONNECTION_STATE_CONNECTED;
        set_deadline(f, WIFI_DEADLINE_CONNECT, now, s->connectTimeoutMs);
        return out(actions, WIFI_LOG_LOST_IP);
      }
      if (ev == WIFI_FSM_EV_DISCONNECTED) {
        uint8_t actions = take_down(f);
        return fail(f, s, now, actions, WIFI_LOG_DISCONNECTED_RETRY, WIFI_LOG_DISCONNECTED_GIVE_UP);
      }
      break;

    default:
      /* Corrupted state: back to a known one. Nothing was running that the
       * FSM knows of; a pairing DOWN is still owed if UP was announced. */
      {
        uint8_t actions = take_down(f);
        f->state = WIFI_CONNECTION_STATE_IDLE;
        clear_deadline(f);
        return out(actions, WIFI_LOG_IGNORED);
      }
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
