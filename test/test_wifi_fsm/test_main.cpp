// Host-side tests for the Wi-Fi station state machine (ISS-044, ISS-041).
// Run with:  pio test -e native -f test_wifi_fsm

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unity.h>

#include "wifi_fsm.h"

#define RETRY_MS 20000u
#define CONN_MS WIFI_CONNECT_TIMEOUT_MS

static wifi_fsm_t f;
static wifi_fsm_settings_t on;   // SSID set, auto-reconnect on
static wifi_fsm_settings_t off;  // SSID set, auto-reconnect off
static wifi_fsm_settings_t noSsid;

void setUp(void) {
  wifi_fsm_init(&f);
  on = wifi_fsm_settings(true, true, RETRY_MS, CONN_MS);
  off = wifi_fsm_settings(true, false, RETRY_MS, CONN_MS);
  noSsid = wifi_fsm_settings(false, true, RETRY_MS, CONN_MS);
}
void tearDown(void) {}

/* ------------------------------------------------------------ helpers */

static wifi_fsm_out_t step(const wifi_fsm_settings_t* s, wifi_fsm_event_t ev, uint32_t now) {
  return wifi_fsm_step(&f, s, ev, now);
}

static void force(connection_state_t st, bool up, wifi_deadline_kind_t kind, uint32_t deadline) {
  f.state = st;
  f.upAnnounced = up;
  f.deadlineKind = kind;
  f.deadlineMs = deadline;
}

/* START + BEGIN_OK at `now`: CONNECTING with a connect deadline. */
static void connecting(const wifi_fsm_settings_t* s, uint32_t now) {
  wifi_fsm_out_t o = step(s, WIFI_FSM_EV_START, now);
  TEST_ASSERT_EQUAL_HEX8(WIFI_ACT_BEGIN, o.actions);
  o = step(s, WIFI_FSM_EV_BEGIN_OK, now);
  TEST_ASSERT_EQUAL_HEX8(0, o.actions);
}

/* Through to GOT_IP at `now`. */
static void online(const wifi_fsm_settings_t* s, uint32_t now) {
  connecting(s, now);
  step(s, WIFI_FSM_EV_STA_CONNECTED, now);
  wifi_fsm_out_t o = step(s, WIFI_FSM_EV_GOT_IP, now);
  TEST_ASSERT_EQUAL_HEX8(WIFI_ACT_POST_UP, o.actions);
  TEST_ASSERT_EQUAL(WIFI_CONNECTION_STATE_GOT_IP, f.state);
}

static void assert_state(connection_state_t st, wifi_deadline_kind_t kind, uint32_t deadline) {
  TEST_ASSERT_EQUAL(st, f.state);
  TEST_ASSERT_EQUAL(kind, f.deadlineKind);
  if (kind != WIFI_DEADLINE_NONE) TEST_ASSERT_EQUAL_HEX32(deadline, f.deadlineMs);
  TEST_ASSERT_EQUAL(st == WIFI_CONNECTION_STATE_GOT_IP, f.upAnnounced);
}

/* ------------------------------------------------------------ basics */

void test_init_is_idle_nothing_announced(void) {
  memset(&f, 0xA5, sizeof(f));
  wifi_fsm_init(&f);
  assert_state(WIFI_CONNECTION_STATE_IDLE, WIFI_DEADLINE_NONE, 0);
  TEST_ASSERT_EQUAL_UINT32(0, f.beginFailures);
}

void test_null_arguments_do_nothing(void) {
  wifi_fsm_out_t o = wifi_fsm_step(NULL, &on, WIFI_FSM_EV_START, 0);
  TEST_ASSERT_EQUAL_HEX8(0, o.actions);
  o = wifi_fsm_step(&f, NULL, WIFI_FSM_EV_START, 0);
  TEST_ASSERT_EQUAL_HEX8(0, o.actions);
  TEST_ASSERT_EQUAL(WIFI_CONNECTION_STATE_IDLE, f.state);
  TEST_ASSERT_FALSE(wifi_fsm_deadline_due(NULL, 0));
  wifi_fsm_init(NULL);
}

void test_start_begins_with_connect_deadline(void) {
  wifi_fsm_out_t o = step(&on, WIFI_FSM_EV_START, 1000);
  TEST_ASSERT_EQUAL_HEX8(WIFI_ACT_BEGIN, o.actions);
  TEST_ASSERT_EQUAL(WIFI_LOG_CONNECTING, o.log);
  assert_state(WIFI_CONNECTION_STATE_CONNECTING, WIFI_DEADLINE_CONNECT, 1000 + CONN_MS);
}

void test_start_begins_with_auto_reconnect_off_too(void) {
  wifi_fsm_out_t o = step(&off, WIFI_FSM_EV_START, 0);
  TEST_ASSERT_EQUAL_HEX8(WIFI_ACT_BEGIN, o.actions);
}

/* ------------------------------------------------------------ empty SSID */

void test_empty_ssid_start_never_begins(void) {
  wifi_fsm_out_t o = step(&noSsid, WIFI_FSM_EV_START, 0);
  TEST_ASSERT_EQUAL_HEX8(0, o.actions);
  TEST_ASSERT_EQUAL(WIFI_LOG_STATION_DISABLED, o.log);
  assert_state(WIFI_CONNECTION_STATE_IDLE, WIFI_DEADLINE_NONE, 0);
  for (uint32_t t = 0; t < 10u * 60u * 1000u; t += 1000u) {
    o = step(&noSsid, WIFI_FSM_EV_TICK, t);
    TEST_ASSERT_EQUAL_HEX8(0, o.actions);
  }
  TEST_ASSERT_EQUAL(WIFI_CONNECTION_STATE_IDLE, f.state);
}

void test_empty_ssid_ignores_sta_events(void) {
  step(&noSsid, WIFI_FSM_EV_START, 0);
  const wifi_fsm_event_t evs[] = {WIFI_FSM_EV_STA_CONNECTED, WIFI_FSM_EV_GOT_IP, WIFI_FSM_EV_LOST_IP,
                                  WIFI_FSM_EV_DISCONNECTED, WIFI_FSM_EV_BEGIN_OK,
                                  WIFI_FSM_EV_BEGIN_CONNECTED, WIFI_FSM_EV_BEGIN_FAILED,
                                  WIFI_FSM_EV_START};
  for (size_t i = 0; i < sizeof(evs) / sizeof(evs[0]); i++) {
    wifi_fsm_out_t o = step(&noSsid, evs[i], 5);
    TEST_ASSERT_EQUAL_HEX8(0, o.actions);
    assert_state(WIFI_CONNECTION_STATE_IDLE, WIFI_DEADLINE_NONE, 0);
  }
}

void test_ssid_empty_helper(void) {
  TEST_ASSERT_TRUE(wifi_fsm_ssid_empty(NULL));
  TEST_ASSERT_TRUE(wifi_fsm_ssid_empty(""));
  TEST_ASSERT_FALSE(wifi_fsm_ssid_empty("a"));
  TEST_ASSERT_FALSE(wifi_fsm_ssid_empty(" "));
}

/* ------------------------------------------------------------ WiFi.begin() result (ISS-044) */

void test_begin_failed_schedules_retry_when_on(void) {
  step(&on, WIFI_FSM_EV_START, 1000);
  wifi_fsm_out_t o = step(&on, WIFI_FSM_EV_BEGIN_FAILED, 1000);
  TEST_ASSERT_EQUAL_HEX8(0, o.actions);
  TEST_ASSERT_EQUAL(WIFI_LOG_BEGIN_FAILED_RETRY, o.log);
  assert_state(WIFI_CONNECTION_STATE_RETRY_WAIT, WIFI_DEADLINE_RETRY, 1000 + RETRY_MS);
  TEST_ASSERT_EQUAL_UINT32(1, f.beginFailures);

  o = step(&on, WIFI_FSM_EV_TICK, 1000 + RETRY_MS - 1);
  TEST_ASSERT_EQUAL_HEX8(0, o.actions);
  o = step(&on, WIFI_FSM_EV_TICK, 1000 + RETRY_MS);
  TEST_ASSERT_EQUAL_HEX8(WIFI_ACT_BEGIN, o.actions);
  // the failure WARN already said a retry follows: the retry line is DEBUG
  TEST_ASSERT_EQUAL(WIFI_LOG_RECONNECTING_QUIET, o.log);
  assert_state(WIFI_CONNECTION_STATE_CONNECTING, WIFI_DEADLINE_CONNECT, 1000 + RETRY_MS + CONN_MS);
}

void test_begin_failed_repeatedly_keeps_retrying(void) {
  uint32_t t = 0;
  step(&on, WIFI_FSM_EV_START, t);
  for (int i = 1; i <= 50; i++) {
    step(&on, WIFI_FSM_EV_BEGIN_FAILED, t);
    TEST_ASSERT_EQUAL_UINT32((uint32_t)i, f.beginFailures);
    t += RETRY_MS;
    wifi_fsm_out_t o = step(&on, WIFI_FSM_EV_TICK, t);
    TEST_ASSERT_EQUAL_HEX8(WIFI_ACT_BEGIN, o.actions);
  }
  step(&on, WIFI_FSM_EV_BEGIN_OK, t);
  step(&on, WIFI_FSM_EV_GOT_IP, t);
  TEST_ASSERT_EQUAL_UINT32(0, f.beginFailures);
}

void test_begin_failed_gives_up_when_off(void) {
  step(&off, WIFI_FSM_EV_START, 0);
  wifi_fsm_out_t o = step(&off, WIFI_FSM_EV_BEGIN_FAILED, 0);
  TEST_ASSERT_EQUAL_HEX8(0, o.actions);
  TEST_ASSERT_EQUAL(WIFI_LOG_BEGIN_FAILED_GIVE_UP, o.log);
  assert_state(WIFI_CONNECTION_STATE_IDLE, WIFI_DEADLINE_NONE, 0);
  for (uint32_t t = 0; t < 3600u * 1000u; t += 997u) {
    o = step(&off, WIFI_FSM_EV_TICK, t);
    TEST_ASSERT_EQUAL_HEX8(0, o.actions);
  }
}

void test_begin_ok_keeps_connecting(void) {
  step(&on, WIFI_FSM_EV_START, 7);
  wifi_fsm_out_t o = step(&on, WIFI_FSM_EV_BEGIN_OK, 9);
  TEST_ASSERT_EQUAL_HEX8(0, o.actions);
  TEST_ASSERT_EQUAL(WIFI_LOG_NONE, o.log);
  assert_state(WIFI_CONNECTION_STATE_CONNECTING, WIFI_DEADLINE_CONNECT, 7 + CONN_MS);
}

void test_begin_already_connected_announces_up(void) {
  force(WIFI_CONNECTION_STATE_RETRY_WAIT, false, WIFI_DEADLINE_RETRY, 100);
  wifi_fsm_out_t o = step(&on, WIFI_FSM_EV_TICK, 100);
  TEST_ASSERT_EQUAL_HEX8(WIFI_ACT_BEGIN, o.actions);
  o = step(&on, WIFI_FSM_EV_BEGIN_CONNECTED, 100);
  TEST_ASSERT_EQUAL_HEX8(WIFI_ACT_POST_UP, o.actions);
  TEST_ASSERT_EQUAL(WIFI_LOG_ALREADY_CONNECTED, o.log);
  assert_state(WIFI_CONNECTION_STATE_GOT_IP, WIFI_DEADLINE_NONE, 0);
  // the late GOT_IP event (if any) does not announce twice
  o = step(&on, WIFI_FSM_EV_GOT_IP, 200);
  TEST_ASSERT_EQUAL_HEX8(0, o.actions);
}

void test_begin_results_ignored_outside_connecting(void) {
  const connection_state_t states[] = {WIFI_CONNECTION_STATE_IDLE, WIFI_CONNECTION_STATE_CONNECTED,
                                       WIFI_CONNECTION_STATE_RETRY_WAIT, WIFI_CONNECTION_STATE_GOT_IP};
  const wifi_fsm_event_t evs[] = {WIFI_FSM_EV_BEGIN_OK, WIFI_FSM_EV_BEGIN_CONNECTED, WIFI_FSM_EV_BEGIN_FAILED};
  for (size_t i = 0; i < 4; i++) {
    for (size_t j = 0; j < 3; j++) {
      bool up = states[i] == WIFI_CONNECTION_STATE_GOT_IP;
      wifi_deadline_kind_t k = states[i] == WIFI_CONNECTION_STATE_CONNECTED ? WIFI_DEADLINE_CONNECT
                               : states[i] == WIFI_CONNECTION_STATE_RETRY_WAIT ? WIFI_DEADLINE_RETRY
                                                                              : WIFI_DEADLINE_NONE;
      force(states[i], up, k, 5000);
      wifi_fsm_out_t o = step(&on, evs[j], 10);
      TEST_ASSERT_EQUAL_HEX8(0, o.actions);
      TEST_ASSERT_EQUAL(WIFI_LOG_IGNORED, o.log);
      assert_state(states[i], k, 5000);
    }
  }
}

/* ------------------------------------------------------------ connect time limit */

void test_connect_limit_in_connecting_retries_when_on(void) {
  connecting(&on, 500);
  wifi_fsm_out_t o = step(&on, WIFI_FSM_EV_TICK, 500 + CONN_MS - 1);
  TEST_ASSERT_EQUAL_HEX8(0, o.actions);
  TEST_ASSERT_EQUAL(WIFI_CONNECTION_STATE_CONNECTING, f.state);
  o = step(&on, WIFI_FSM_EV_TICK, 500 + CONN_MS);
  TEST_ASSERT_EQUAL_HEX8(WIFI_ACT_DISCONNECT, o.actions);
  TEST_ASSERT_EQUAL(WIFI_LOG_TIMEOUT_RETRY, o.log);
  assert_state(WIFI_CONNECTION_STATE_RETRY_WAIT, WIFI_DEADLINE_RETRY, 500 + CONN_MS + RETRY_MS);
  // the DISCONNECTED raised by our own disconnect does not move the retry
  o = step(&on, WIFI_FSM_EV_DISCONNECTED, 500 + CONN_MS + 10);
  TEST_ASSERT_EQUAL_HEX8(0, o.actions);
  assert_state(WIFI_CONNECTION_STATE_RETRY_WAIT, WIFI_DEADLINE_RETRY, 500 + CONN_MS + RETRY_MS);
  o = step(&on, WIFI_FSM_EV_TICK, 500 + CONN_MS + RETRY_MS);
  TEST_ASSERT_EQUAL_HEX8(WIFI_ACT_BEGIN, o.actions);
}

void test_connect_limit_in_connecting_gives_up_when_off(void) {
  connecting(&off, 0);
  wifi_fsm_out_t o = step(&off, WIFI_FSM_EV_TICK, CONN_MS);
  TEST_ASSERT_EQUAL_HEX8(WIFI_ACT_DISCONNECT, o.actions);
  TEST_ASSERT_EQUAL(WIFI_LOG_TIMEOUT_GIVE_UP, o.log);
  assert_state(WIFI_CONNECTION_STATE_IDLE, WIFI_DEADLINE_NONE, 0);
  o = step(&off, WIFI_FSM_EV_DISCONNECTED, CONN_MS + 5);
  TEST_ASSERT_EQUAL_HEX8(0, o.actions);
  for (uint32_t t = CONN_MS; t < CONN_MS + 600000u; t += 1000u) {
    TEST_ASSERT_EQUAL_HEX8(0, step(&off, WIFI_FSM_EV_TICK, t).actions);
  }
}

void test_connect_limit_restarts_on_association(void) {
  connecting(&on, 0);
  wifi_fsm_out_t o = step(&on, WIFI_FSM_EV_STA_CONNECTED, 25000);
  TEST_ASSERT_EQUAL_HEX8(0, o.actions);
  TEST_ASSERT_EQUAL(WIFI_LOG_ASSOCIATED, o.log);
  assert_state(WIFI_CONNECTION_STATE_CONNECTED, WIFI_DEADLINE_CONNECT, 25000 + CONN_MS);
  // the first limit (30 s after begin) no longer applies
  TEST_ASSERT_EQUAL_HEX8(0, step(&on, WIFI_FSM_EV_TICK, CONN_MS).actions);
  TEST_ASSERT_EQUAL(WIFI_CONNECTION_STATE_CONNECTED, f.state);
}

void test_connect_limit_in_connected_without_ip_when_on(void) {
  connecting(&on, 0);
  step(&on, WIFI_FSM_EV_STA_CONNECTED, 1000);
  TEST_ASSERT_EQUAL_HEX8(0, step(&on, WIFI_FSM_EV_TICK, 1000 + CONN_MS - 1).actions);
  wifi_fsm_out_t o = step(&on, WIFI_FSM_EV_TICK, 1000 + CONN_MS);
  TEST_ASSERT_EQUAL_HEX8(WIFI_ACT_DISCONNECT, o.actions);
  TEST_ASSERT_EQUAL(WIFI_LOG_TIMEOUT_RETRY, o.log);
  assert_state(WIFI_CONNECTION_STATE_RETRY_WAIT, WIFI_DEADLINE_RETRY, 1000 + CONN_MS + RETRY_MS);
}

/* Owner decision (ISS-044 review): auto-reconnect off waits for DHCP
 * indefinitely once associated. */
void test_connected_without_ip_waits_indefinitely_when_off(void) {
  connecting(&off, 0);
  wifi_fsm_out_t o = step(&off, WIFI_FSM_EV_STA_CONNECTED, 1000);
  TEST_ASSERT_EQUAL(WIFI_LOG_ASSOCIATED, o.log);
  assert_state(WIFI_CONNECTION_STATE_CONNECTED, WIFI_DEADLINE_NONE, 0);
  for (uint32_t t = 1000; t < 1000u + 3600u * 1000u; t += 1000u) {
    o = step(&off, WIFI_FSM_EV_TICK, t);
    TEST_ASSERT_EQUAL_HEX8(0, o.actions);
  }
  assert_state(WIFI_CONNECTION_STATE_CONNECTED, WIFI_DEADLINE_NONE, 0);
  // leaves only on GOT_IP ...
  TEST_ASSERT_EQUAL_HEX8(WIFI_ACT_POST_UP, step(&off, WIFI_FSM_EV_GOT_IP, 3700000u).actions);
  // ... or on DISCONNECTED (-> IDLE)
  wifi_fsm_init(&f);
  connecting(&off, 0);
  step(&off, WIFI_FSM_EV_STA_CONNECTED, 1000);
  step(&off, WIFI_FSM_EV_TICK, 1000 + CONN_MS);
  o = step(&off, WIFI_FSM_EV_DISCONNECTED, 1000 + CONN_MS + 1);
  TEST_ASSERT_EQUAL_HEX8(0, o.actions);
  TEST_ASSERT_EQUAL(WIFI_LOG_DISCONNECTED_GIVE_UP, o.log);
  assert_state(WIFI_CONNECTION_STATE_IDLE, WIFI_DEADLINE_NONE, 0);
}

/* The CONNECTING (association) limit stays for auto-reconnect off too. */
void test_connecting_limit_still_applies_when_off(void) {
  connecting(&off, 0);
  wifi_fsm_out_t o = step(&off, WIFI_FSM_EV_TICK, CONN_MS);
  TEST_ASSERT_EQUAL_HEX8(WIFI_ACT_DISCONNECT, o.actions);
  TEST_ASSERT_EQUAL(WIFI_LOG_TIMEOUT_GIVE_UP, o.log);
}

/* Owner's scenario: off, GOT_IP -> LOST_IP -> 10 min without an IP stays
 * CONNECTED with one DOWN -> GOT_IP -> one UP. */
void test_lost_ip_waits_for_dhcp_ten_minutes_when_off(void) {
  online(&off, 0);
  int ups = 0, downs = 0;
  wifi_fsm_out_t o = step(&off, WIFI_FSM_EV_LOST_IP, 1000);
  if (o.actions & WIFI_ACT_POST_DOWN) downs++;
  TEST_ASSERT_EQUAL(WIFI_LOG_LOST_IP, o.log);
  assert_state(WIFI_CONNECTION_STATE_CONNECTED, WIFI_DEADLINE_NONE, 0);
  for (uint32_t t = 2000; t <= 1000u + 600000u; t += 1000u) {
    o = step(&off, WIFI_FSM_EV_TICK, t);
    if (o.actions & WIFI_ACT_POST_DOWN) downs++;
    if (o.actions & WIFI_ACT_POST_UP) ups++;
    TEST_ASSERT_EQUAL_HEX8(0, o.actions);
    // the adapter's link check: associated without an IP is the normal wait
    TEST_ASSERT_EQUAL(WIFI_FSM_EV_TICK, wifi_fsm_link_check(&f, true, false));
    o = step(&off, WIFI_FSM_EV_LOST_IP, t);  // repeated LOST_IP: nothing
    TEST_ASSERT_EQUAL_HEX8(0, o.actions);
  }
  assert_state(WIFI_CONNECTION_STATE_CONNECTED, WIFI_DEADLINE_NONE, 0);
  o = step(&off, WIFI_FSM_EV_GOT_IP, 700000u);
  if (o.actions & WIFI_ACT_POST_UP) ups++;
  TEST_ASSERT_EQUAL(1, downs);
  TEST_ASSERT_EQUAL(1, ups);
  assert_state(WIFI_CONNECTION_STATE_GOT_IP, WIFI_DEADLINE_NONE, 0);
}

void test_lost_ip_then_dhcp_silent_when_on_still_retries(void) {
  online(&on, 0);
  step(&on, WIFI_FSM_EV_LOST_IP, 1000);
  assert_state(WIFI_CONNECTION_STATE_CONNECTED, WIFI_DEADLINE_CONNECT, 1000 + CONN_MS);
  TEST_ASSERT_EQUAL_HEX8(WIFI_ACT_DISCONNECT, step(&on, WIFI_FSM_EV_TICK, 1000 + CONN_MS).actions);
  TEST_ASSERT_EQUAL(WIFI_CONNECTION_STATE_RETRY_WAIT, f.state);
}

void test_deadline_late_tick_still_fires(void) {
  connecting(&on, 0);
  wifi_fsm_out_t o = step(&on, WIFI_FSM_EV_TICK, CONN_MS + 1500);
  TEST_ASSERT_EQUAL_HEX8(WIFI_ACT_DISCONNECT, o.actions);
  // the retry is counted from the tick that noticed the limit
  assert_state(WIFI_CONNECTION_STATE_RETRY_WAIT, WIFI_DEADLINE_RETRY, CONN_MS + 1500 + RETRY_MS);
  o = step(&on, WIFI_FSM_EV_TICK, CONN_MS + 1500 + RETRY_MS + 999);
  TEST_ASSERT_EQUAL_HEX8(WIFI_ACT_BEGIN, o.actions);
}

void test_deadline_fires_once(void) {
  connecting(&on, 0);
  TEST_ASSERT_EQUAL_HEX8(WIFI_ACT_DISCONNECT, step(&on, WIFI_FSM_EV_TICK, CONN_MS).actions);
  TEST_ASSERT_EQUAL_HEX8(0, step(&on, WIFI_FSM_EV_TICK, CONN_MS).actions);
  TEST_ASSERT_EQUAL_HEX8(0, step(&on, WIFI_FSM_EV_TICK, CONN_MS + 1).actions);
}

/* ------------------------------------------------------------ time */

void test_millis_wrap_connect_deadline(void) {
  const uint32_t t0 = 0xFFFFF000u;  // 4096 ms before the wrap
  connecting(&on, t0);
  TEST_ASSERT_EQUAL_HEX32(t0 + CONN_MS, f.deadlineMs);  // wrapped value
  TEST_ASSERT_EQUAL_HEX8(0, step(&on, WIFI_FSM_EV_TICK, 0xFFFFFFFFu).actions);
  TEST_ASSERT_EQUAL_HEX8(0, step(&on, WIFI_FSM_EV_TICK, 0u).actions);
  TEST_ASSERT_EQUAL_HEX8(0, step(&on, WIFI_FSM_EV_TICK, t0 + CONN_MS - 1u).actions);
  TEST_ASSERT_EQUAL_HEX8(WIFI_ACT_DISCONNECT, step(&on, WIFI_FSM_EV_TICK, t0 + CONN_MS).actions);
}

void test_millis_wrap_retry_deadline(void) {
  const uint32_t t0 = 0xFFFFFFFFu - 5000u;
  step(&on, WIFI_FSM_EV_START, t0);
  step(&on, WIFI_FSM_EV_BEGIN_FAILED, t0);
  TEST_ASSERT_EQUAL_HEX8(0, step(&on, WIFI_FSM_EV_TICK, 0xFFFFFFFFu).actions);
  TEST_ASSERT_EQUAL_HEX8(0, step(&on, WIFI_FSM_EV_TICK, 100u).actions);
  TEST_ASSERT_EQUAL_HEX8(WIFI_ACT_BEGIN, step(&on, WIFI_FSM_EV_TICK, t0 + RETRY_MS).actions);
}

void test_retry_delay_clamped(void) {
  wifi_fsm_settings_t big = wifi_fsm_settings(true, true, 0xFFFFFFFFu, CONN_MS);
  TEST_ASSERT_EQUAL_HEX32(WIFI_FSM_MAX_DELAY_MS, big.retryMs);
  step(&big, WIFI_FSM_EV_START, 0);
  step(&big, WIFI_FSM_EV_BEGIN_FAILED, 0);
  // without the clamp the deadline would be 0xFFFFFFFF = "1 ms ago": due at once
  TEST_ASSERT_EQUAL_HEX8(0, step(&big, WIFI_FSM_EV_TICK, 1000).actions);
  TEST_ASSERT_EQUAL_HEX8(0, step(&big, WIFI_FSM_EV_TICK, WIFI_FSM_MAX_DELAY_MS - 1u).actions);
  TEST_ASSERT_EQUAL_HEX8(WIFI_ACT_BEGIN, step(&big, WIFI_FSM_EV_TICK, WIFI_FSM_MAX_DELAY_MS).actions);
}

void test_retry_delay_zero_is_due_on_next_tick(void) {
  wifi_fsm_settings_t zero = wifi_fsm_settings(true, true, 0, CONN_MS);
  step(&zero, WIFI_FSM_EV_START, 50);
  step(&zero, WIFI_FSM_EV_BEGIN_FAILED, 50);
  TEST_ASSERT_EQUAL_HEX8(WIFI_ACT_BEGIN, step(&zero, WIFI_FSM_EV_TICK, 50).actions);
}

void test_tick_without_deadline_does_nothing(void) {
  const connection_state_t states[] = {WIFI_CONNECTION_STATE_IDLE, WIFI_CONNECTION_STATE_GOT_IP};
  for (size_t i = 0; i < 2; i++) {
    force(states[i], states[i] == WIFI_CONNECTION_STATE_GOT_IP, WIFI_DEADLINE_NONE, 0);
    for (uint32_t t = 0; t < 0xF0000000u; t += 0x01000000u) {
      wifi_fsm_out_t o = step(&on, WIFI_FSM_EV_TICK, t);
      TEST_ASSERT_EQUAL_HEX8(0, o.actions);
      TEST_ASSERT_EQUAL(WIFI_LOG_NONE, o.log);
    }
    TEST_ASSERT_EQUAL(states[i], f.state);
  }
}

void test_stray_deadline_in_idle_or_got_ip_is_dropped(void) {
  force(WIFI_CONNECTION_STATE_GOT_IP, true, WIFI_DEADLINE_RETRY, 10);
  wifi_fsm_out_t o = step(&on, WIFI_FSM_EV_TICK, 5);  // even before it is due
  TEST_ASSERT_EQUAL_HEX8(0, o.actions);
  assert_state(WIFI_CONNECTION_STATE_GOT_IP, WIFI_DEADLINE_NONE, 0);
  force(WIFI_CONNECTION_STATE_IDLE, false, WIFI_DEADLINE_CONNECT, 10);
  TEST_ASSERT_EQUAL_HEX8(0, step(&on, WIFI_FSM_EV_TICK, 10).actions);
  assert_state(WIFI_CONNECTION_STATE_IDLE, WIFI_DEADLINE_NONE, 0);
}

/* A waiting state with the wrong deadline or none would wait forever: it
 * recovers like a failure (review of ISS-044). */
void test_waiting_state_without_its_deadline_recovers(void) {
  const connection_state_t states[] = {WIFI_CONNECTION_STATE_CONNECTING, WIFI_CONNECTION_STATE_CONNECTED,
                                       WIFI_CONNECTION_STATE_RETRY_WAIT};
  for (size_t i = 0; i < 3; i++) {
    for (int k = 0; k < 2; k++) {
      // the wrong kind, or none
      wifi_deadline_kind_t wrong = k == 0 ? WIFI_DEADLINE_NONE
                                   : states[i] == WIFI_CONNECTION_STATE_RETRY_WAIT ? WIFI_DEADLINE_CONNECT
                                                                                   : WIFI_DEADLINE_RETRY;
      force(states[i], false, wrong, 999999u);  // not due: must not matter
      wifi_fsm_out_t o = step(&on, WIFI_FSM_EV_TICK, 100);
      TEST_ASSERT_EQUAL_HEX8(WIFI_ACT_DISCONNECT, o.actions);
      TEST_ASSERT_EQUAL(WIFI_LOG_RECOVERED, o.log);
      assert_state(WIFI_CONNECTION_STATE_RETRY_WAIT, WIFI_DEADLINE_RETRY, 100 + RETRY_MS);
      // and the retry follows
      TEST_ASSERT_EQUAL_HEX8(WIFI_ACT_BEGIN, step(&on, WIFI_FSM_EV_TICK, 100 + RETRY_MS).actions);

      force(states[i], false, wrong, 999999u);
      o = step(&off, WIFI_FSM_EV_TICK, 100);
      if (states[i] == WIFI_CONNECTION_STATE_CONNECTED) {
        // off: CONNECTED waits for DHCP without a deadline; a stray one is dropped
        TEST_ASSERT_EQUAL_HEX8(0, o.actions);
        assert_state(WIFI_CONNECTION_STATE_CONNECTED, WIFI_DEADLINE_NONE, 0);
      } else {
        TEST_ASSERT_EQUAL_HEX8(WIFI_ACT_DISCONNECT, o.actions);
        assert_state(WIFI_CONNECTION_STATE_IDLE, WIFI_DEADLINE_NONE, 0);
      }
    }
  }
}

/* ------------------------------------------------------------ GOT_IP in waiting states (ISS-041) */

void test_got_ip_in_retry_wait_posts_up_once(void) {
  step(&on, WIFI_FSM_EV_START, 0);
  step(&on, WIFI_FSM_EV_BEGIN_FAILED, 0);
  wifi_fsm_out_t o = step(&on, WIFI_FSM_EV_GOT_IP, 100);
  TEST_ASSERT_EQUAL_HEX8(WIFI_ACT_POST_UP, o.actions);
  TEST_ASSERT_EQUAL(WIFI_LOG_GOT_IP, o.log);
  assert_state(WIFI_CONNECTION_STATE_GOT_IP, WIFI_DEADLINE_NONE, 0);
  TEST_ASSERT_EQUAL_HEX8(0, step(&on, WIFI_FSM_EV_GOT_IP, 200).actions);
  // the old retry time passes: no begin
  TEST_ASSERT_EQUAL_HEX8(0, step(&on, WIFI_FSM_EV_TICK, RETRY_MS).actions);
}

void test_got_ip_in_connecting_posts_up_once(void) {
  connecting(&on, 0);
  TEST_ASSERT_EQUAL_HEX8(WIFI_ACT_POST_UP, step(&on, WIFI_FSM_EV_GOT_IP, 10).actions);
  TEST_ASSERT_EQUAL_HEX8(0, step(&on, WIFI_FSM_EV_GOT_IP, 20).actions);
  TEST_ASSERT_EQUAL_HEX8(0, step(&on, WIFI_FSM_EV_STA_CONNECTED, 30).actions);
  assert_state(WIFI_CONNECTION_STATE_GOT_IP, WIFI_DEADLINE_NONE, 0);
  TEST_ASSERT_EQUAL_HEX8(0, step(&on, WIFI_FSM_EV_TICK, CONN_MS).actions);
}

void test_got_ip_in_connected_posts_up(void) {
  connecting(&on, 0);
  step(&on, WIFI_FSM_EV_STA_CONNECTED, 10);
  TEST_ASSERT_EQUAL_HEX8(WIFI_ACT_POST_UP, step(&on, WIFI_FSM_EV_GOT_IP, 20).actions);
  assert_state(WIFI_CONNECTION_STATE_GOT_IP, WIFI_DEADLINE_NONE, 0);
}

void test_sta_connected_in_retry_wait_cancels_retry(void) {
  step(&on, WIFI_FSM_EV_START, 0);
  step(&on, WIFI_FSM_EV_BEGIN_FAILED, 0);
  step(&on, WIFI_FSM_EV_STA_CONNECTED, 500);
  assert_state(WIFI_CONNECTION_STATE_CONNECTED, WIFI_DEADLINE_CONNECT, 500 + CONN_MS);
  TEST_ASSERT_EQUAL_HEX8(0, step(&on, WIFI_FSM_EV_TICK, RETRY_MS).actions);
}

/* ------------------------------------------------------------ link loss and pairing */

void test_lost_ip_posts_down_and_waits_for_dhcp(void) {
  online(&on, 0);
  wifi_fsm_out_t o = step(&on, WIFI_FSM_EV_LOST_IP, 5000);
  TEST_ASSERT_EQUAL_HEX8(WIFI_ACT_POST_DOWN, o.actions);
  TEST_ASSERT_EQUAL(WIFI_LOG_LOST_IP, o.log);
  assert_state(WIFI_CONNECTION_STATE_CONNECTED, WIFI_DEADLINE_CONNECT, 5000 + CONN_MS);
  // a second LOST_IP is ignored (no second DOWN)
  TEST_ASSERT_EQUAL_HEX8(0, step(&on, WIFI_FSM_EV_LOST_IP, 5100).actions);
  // DHCP answers again: one UP
  TEST_ASSERT_EQUAL_HEX8(WIFI_ACT_POST_UP, step(&on, WIFI_FSM_EV_GOT_IP, 6000).actions);
}

void test_lost_ip_then_dhcp_silent_hits_connect_limit(void) {
  online(&on, 0);
  step(&on, WIFI_FSM_EV_LOST_IP, 5000);
  wifi_fsm_out_t o = step(&on, WIFI_FSM_EV_TICK, 5000 + CONN_MS);
  TEST_ASSERT_EQUAL_HEX8(WIFI_ACT_DISCONNECT, o.actions);  // no second DOWN
  TEST_ASSERT_EQUAL(WIFI_CONNECTION_STATE_RETRY_WAIT, f.state);
}

void test_disconnected_in_got_ip_retries_when_on(void) {
  online(&on, 0);
  wifi_fsm_out_t o = step(&on, WIFI_FSM_EV_DISCONNECTED, 9000);
  TEST_ASSERT_EQUAL_HEX8(WIFI_ACT_POST_DOWN, o.actions);
  TEST_ASSERT_EQUAL(WIFI_LOG_DISCONNECTED_RETRY, o.log);
  assert_state(WIFI_CONNECTION_STATE_RETRY_WAIT, WIFI_DEADLINE_RETRY, 9000 + RETRY_MS);
  TEST_ASSERT_EQUAL_HEX8(0, step(&on, WIFI_FSM_EV_DISCONNECTED, 9100).actions);
  TEST_ASSERT_EQUAL_HEX8(0, step(&on, WIFI_FSM_EV_LOST_IP, 9200).actions);
}

void test_disconnected_in_got_ip_goes_idle_when_off(void) {
  online(&off, 0);
  wifi_fsm_out_t o = step(&off, WIFI_FSM_EV_DISCONNECTED, 9000);
  TEST_ASSERT_EQUAL_HEX8(WIFI_ACT_POST_DOWN, o.actions);
  TEST_ASSERT_EQUAL(WIFI_LOG_DISCONNECTED_GIVE_UP, o.log);
  assert_state(WIFI_CONNECTION_STATE_IDLE, WIFI_DEADLINE_NONE, 0);  // was: stayed GOT_IP
  TEST_ASSERT_EQUAL_HEX8(0, step(&off, WIFI_FSM_EV_DISCONNECTED, 9100).actions);
  TEST_ASSERT_EQUAL_HEX8(0, step(&off, WIFI_FSM_EV_LOST_IP, 9200).actions);
}

void test_disconnected_while_connecting_or_associated_when_off(void) {
  connecting(&off, 0);
  wifi_fsm_out_t o = step(&off, WIFI_FSM_EV_DISCONNECTED, 10);
  TEST_ASSERT_EQUAL_HEX8(0, o.actions);
  TEST_ASSERT_EQUAL(WIFI_LOG_DISCONNECTED_GIVE_UP, o.log);
  assert_state(WIFI_CONNECTION_STATE_IDLE, WIFI_DEADLINE_NONE, 0);

  wifi_fsm_init(&f);
  connecting(&off, 0);
  step(&off, WIFI_FSM_EV_STA_CONNECTED, 5);
  o = step(&off, WIFI_FSM_EV_DISCONNECTED, 10);
  TEST_ASSERT_EQUAL_HEX8(0, o.actions);
  assert_state(WIFI_CONNECTION_STATE_IDLE, WIFI_DEADLINE_NONE, 0);
}

void test_disconnected_while_connecting_or_associated_when_on(void) {
  connecting(&on, 0);
  wifi_fsm_out_t o = step(&on, WIFI_FSM_EV_DISCONNECTED, 10);
  TEST_ASSERT_EQUAL_HEX8(0, o.actions);
  TEST_ASSERT_EQUAL(WIFI_LOG_DISCONNECTED_RETRY, o.log);
  assert_state(WIFI_CONNECTION_STATE_RETRY_WAIT, WIFI_DEADLINE_RETRY, 10 + RETRY_MS);

  wifi_fsm_init(&f);
  connecting(&on, 0);
  step(&on, WIFI_FSM_EV_STA_CONNECTED, 5);
  o = step(&on, WIFI_FSM_EV_DISCONNECTED, 10);
  TEST_ASSERT_EQUAL_HEX8(0, o.actions);
  assert_state(WIFI_CONNECTION_STATE_RETRY_WAIT, WIFI_DEADLINE_RETRY, 10 + RETRY_MS);
}

void test_disconnected_in_retry_wait_keeps_deadline(void) {
  step(&on, WIFI_FSM_EV_START, 0);
  step(&on, WIFI_FSM_EV_BEGIN_FAILED, 0);
  for (uint32_t t = 1000; t < RETRY_MS; t += 1000) {
    wifi_fsm_out_t o = step(&on, WIFI_FSM_EV_DISCONNECTED, t);
    TEST_ASSERT_EQUAL_HEX8(0, o.actions);
    TEST_ASSERT_EQUAL(WIFI_LOG_DISCONNECTED_WAITING, o.log);
    assert_state(WIFI_CONNECTION_STATE_RETRY_WAIT, WIFI_DEADLINE_RETRY, RETRY_MS);
  }
  TEST_ASSERT_EQUAL_HEX8(WIFI_ACT_BEGIN, step(&on, WIFI_FSM_EV_TICK, RETRY_MS).actions);
}

/* Arduino-ESP32 retries once by itself after the first disconnect, and an
 * attempt reported failed may still be running: a link that comes up in IDLE
 * (auto-reconnect off) is reported, but nothing is retried. */
void test_idle_given_up_reports_link_that_comes_up(void) {
  connecting(&off, 0);
  step(&off, WIFI_FSM_EV_DISCONNECTED, 10);
  TEST_ASSERT_EQUAL(WIFI_CONNECTION_STATE_IDLE, f.state);
  wifi_fsm_out_t o = step(&off, WIFI_FSM_EV_STA_CONNECTED, 20);
  TEST_ASSERT_EQUAL_HEX8(0, o.actions);
  assert_state(WIFI_CONNECTION_STATE_CONNECTED, WIFI_DEADLINE_NONE, 0);  // off: waits for DHCP
  o = step(&off, WIFI_FSM_EV_GOT_IP, 30);
  TEST_ASSERT_EQUAL_HEX8(WIFI_ACT_POST_UP, o.actions);
  o = step(&off, WIFI_FSM_EV_DISCONNECTED, 40);
  TEST_ASSERT_EQUAL_HEX8(WIFI_ACT_POST_DOWN, o.actions);
  assert_state(WIFI_CONNECTION_STATE_IDLE, WIFI_DEADLINE_NONE, 0);
}

void test_idle_given_up_got_ip_directly(void) {
  step(&off, WIFI_FSM_EV_START, 0);
  step(&off, WIFI_FSM_EV_BEGIN_FAILED, 0);
  TEST_ASSERT_EQUAL_HEX8(WIFI_ACT_POST_UP, step(&off, WIFI_FSM_EV_GOT_IP, 5).actions);
  assert_state(WIFI_CONNECTION_STATE_GOT_IP, WIFI_DEADLINE_NONE, 0);
}

void test_idle_associated_without_ip_when_off_never_begins(void) {
  connecting(&off, 0);
  step(&off, WIFI_FSM_EV_DISCONNECTED, 10);
  step(&off, WIFI_FSM_EV_STA_CONNECTED, 20);
  // waits for DHCP (owner decision), never begins, never disconnects
  for (uint32_t t = 20; t < 20u + 10u * CONN_MS; t += 1000u) {
    TEST_ASSERT_EQUAL_HEX8(0, step(&off, WIFI_FSM_EV_TICK, t).actions);
  }
  assert_state(WIFI_CONNECTION_STATE_CONNECTED, WIFI_DEADLINE_NONE, 0);
}

/* ------------------------------------------------------------ stop */

void test_stop_in_got_ip_posts_down_and_switches_sta_off(void) {
  online(&on, 0);
  wifi_fsm_out_t o = step(&on, WIFI_FSM_EV_STOP, 100);
  TEST_ASSERT_EQUAL_HEX8(WIFI_ACT_POST_DOWN | WIFI_ACT_STA_OFF, o.actions);
  TEST_ASSERT_EQUAL(WIFI_LOG_STOPPED, o.log);
  assert_state(WIFI_CONNECTION_STATE_IDLE, WIFI_DEADLINE_NONE, 0);
}

void test_stop_without_ip_only_switches_sta_off(void) {
  const connection_state_t states[] = {WIFI_CONNECTION_STATE_IDLE, WIFI_CONNECTION_STATE_CONNECTING,
                                       WIFI_CONNECTION_STATE_CONNECTED, WIFI_CONNECTION_STATE_RETRY_WAIT};
  for (size_t i = 0; i < 4; i++) {
    force(states[i], false, WIFI_DEADLINE_RETRY, 100);
    wifi_fsm_out_t o = step(&on, WIFI_FSM_EV_STOP, 50);
    TEST_ASSERT_EQUAL_HEX8(WIFI_ACT_STA_OFF, o.actions);
    assert_state(WIFI_CONNECTION_STATE_IDLE, WIFI_DEADLINE_NONE, 0);
    TEST_ASSERT_EQUAL_HEX8(0, step(&on, WIFI_FSM_EV_TICK, 200).actions);
  }
}

void test_stop_then_start_again(void) {
  online(&on, 0);
  step(&on, WIFI_FSM_EV_STOP, 10);
  wifi_fsm_out_t o = step(&on, WIFI_FSM_EV_START, 20);
  TEST_ASSERT_EQUAL_HEX8(WIFI_ACT_BEGIN, o.actions);
  TEST_ASSERT_EQUAL(WIFI_CONNECTION_STATE_CONNECTING, f.state);
}

/* ------------------------------------------------------------ every state x event */

typedef struct {
  connection_state_t from;
  wifi_fsm_event_t ev;
  bool due;                 // TICK: at the deadline (else 1 ms before)
  uint8_t actionsOn, actionsOff;
  connection_state_t toOn, toOff;
} row_t;

#define S_I WIFI_CONNECTION_STATE_IDLE
#define S_C WIFI_CONNECTION_STATE_CONNECTING
#define S_A WIFI_CONNECTION_STATE_CONNECTED
#define S_R WIFI_CONNECTION_STATE_RETRY_WAIT
#define S_G WIFI_CONNECTION_STATE_GOT_IP
#define UP WIFI_ACT_POST_UP
#define DN WIFI_ACT_POST_DOWN
#define BG WIFI_ACT_BEGIN
#define DC WIFI_ACT_DISCONNECT
#define OF WIFI_ACT_STA_OFF

static const row_t kTable[] = {
  // from  event                          due    on       off      toOn toOff
  {S_I, WIFI_FSM_EV_START,              false, BG,      BG,      S_C, S_C},
  {S_I, WIFI_FSM_EV_STA_CONNECTED,      false, 0,       0,       S_A, S_A},
  {S_I, WIFI_FSM_EV_GOT_IP,             false, UP,      UP,      S_G, S_G},
  {S_I, WIFI_FSM_EV_LOST_IP,            false, 0,       0,       S_I, S_I},
  {S_I, WIFI_FSM_EV_DISCONNECTED,       false, 0,       0,       S_I, S_I},
  {S_I, WIFI_FSM_EV_TICK,               true,  0,       0,       S_I, S_I},
  {S_I, WIFI_FSM_EV_BEGIN_OK,           false, 0,       0,       S_I, S_I},
  {S_I, WIFI_FSM_EV_BEGIN_CONNECTED,    false, 0,       0,       S_I, S_I},
  {S_I, WIFI_FSM_EV_BEGIN_FAILED,       false, 0,       0,       S_I, S_I},
  {S_I, WIFI_FSM_EV_STOP,               false, OF,      OF,      S_I, S_I},

  {S_C, WIFI_FSM_EV_START,              false, 0,       0,       S_C, S_C},
  {S_C, WIFI_FSM_EV_STA_CONNECTED,      false, 0,       0,       S_A, S_A},
  {S_C, WIFI_FSM_EV_GOT_IP,             false, UP,      UP,      S_G, S_G},
  {S_C, WIFI_FSM_EV_LOST_IP,            false, 0,       0,       S_C, S_C},
  {S_C, WIFI_FSM_EV_DISCONNECTED,       false, 0,       0,       S_R, S_I},
  {S_C, WIFI_FSM_EV_TICK,               false, 0,       0,       S_C, S_C},
  {S_C, WIFI_FSM_EV_TICK,               true,  DC,      DC,      S_R, S_I},
  {S_C, WIFI_FSM_EV_BEGIN_OK,           false, 0,       0,       S_C, S_C},
  {S_C, WIFI_FSM_EV_BEGIN_CONNECTED,    false, UP,      UP,      S_G, S_G},
  {S_C, WIFI_FSM_EV_BEGIN_FAILED,       false, 0,       0,       S_R, S_I},
  {S_C, WIFI_FSM_EV_STOP,               false, OF,      OF,      S_I, S_I},

  {S_A, WIFI_FSM_EV_START,              false, 0,       0,       S_A, S_A},
  {S_A, WIFI_FSM_EV_STA_CONNECTED,      false, 0,       0,       S_A, S_A},
  {S_A, WIFI_FSM_EV_GOT_IP,             false, UP,      UP,      S_G, S_G},
  {S_A, WIFI_FSM_EV_LOST_IP,            false, 0,       0,       S_A, S_A},
  {S_A, WIFI_FSM_EV_DISCONNECTED,       false, 0,       0,       S_R, S_I},
  {S_A, WIFI_FSM_EV_TICK,               false, 0,       0,       S_A, S_A},
  // off: CONNECTED has no deadline and waits for DHCP indefinitely (owner)
  {S_A, WIFI_FSM_EV_TICK,               true,  DC,      0,       S_R, S_A},
  {S_A, WIFI_FSM_EV_BEGIN_OK,           false, 0,       0,       S_A, S_A},
  {S_A, WIFI_FSM_EV_BEGIN_CONNECTED,    false, 0,       0,       S_A, S_A},
  {S_A, WIFI_FSM_EV_BEGIN_FAILED,       false, 0,       0,       S_A, S_A},
  {S_A, WIFI_FSM_EV_STOP,               false, OF,      OF,      S_I, S_I},

  // RETRY_WAIT exists only with auto-reconnect on; the "off" column checks that
  // a RETRY_WAIT left over from a setting change still behaves.
  {S_R, WIFI_FSM_EV_START,              false, 0,       0,       S_R, S_R},
  {S_R, WIFI_FSM_EV_STA_CONNECTED,      false, 0,       0,       S_A, S_A},
  {S_R, WIFI_FSM_EV_GOT_IP,             false, UP,      UP,      S_G, S_G},
  {S_R, WIFI_FSM_EV_LOST_IP,            false, 0,       0,       S_R, S_R},
  {S_R, WIFI_FSM_EV_DISCONNECTED,       false, 0,       0,       S_R, S_R},
  {S_R, WIFI_FSM_EV_TICK,               false, 0,       0,       S_R, S_R},
  {S_R, WIFI_FSM_EV_TICK,               true,  BG,      BG,      S_C, S_C},
  {S_R, WIFI_FSM_EV_BEGIN_OK,           false, 0,       0,       S_R, S_R},
  {S_R, WIFI_FSM_EV_BEGIN_CONNECTED,    false, 0,       0,       S_R, S_R},
  {S_R, WIFI_FSM_EV_BEGIN_FAILED,       false, 0,       0,       S_R, S_R},
  {S_R, WIFI_FSM_EV_STOP,               false, OF,      OF,      S_I, S_I},

  {S_G, WIFI_FSM_EV_START,              false, 0,       0,       S_G, S_G},
  {S_G, WIFI_FSM_EV_STA_CONNECTED,      false, 0,       0,       S_G, S_G},
  {S_G, WIFI_FSM_EV_GOT_IP,             false, 0,       0,       S_G, S_G},
  {S_G, WIFI_FSM_EV_LOST_IP,            false, DN,      DN,      S_A, S_A},
  {S_G, WIFI_FSM_EV_DISCONNECTED,       false, DN,      DN,      S_R, S_I},
  {S_G, WIFI_FSM_EV_TICK,               true,  0,       0,       S_G, S_G},
  {S_G, WIFI_FSM_EV_BEGIN_OK,           false, 0,       0,       S_G, S_G},
  {S_G, WIFI_FSM_EV_BEGIN_CONNECTED,    false, 0,       0,       S_G, S_G},
  {S_G, WIFI_FSM_EV_BEGIN_FAILED,       false, 0,       0,       S_G, S_G},
  {S_G, WIFI_FSM_EV_STOP,               false, DN | OF, DN | OF, S_I, S_I},
};

/* The deadline a state must have: CONNECTED has none with auto-reconnect off. */
static wifi_deadline_kind_t natural_deadline(connection_state_t st, bool autoReconnect) {
  if (st == S_C) return WIFI_DEADLINE_CONNECT;
  if (st == S_A) return autoReconnect ? WIFI_DEADLINE_CONNECT : WIFI_DEADLINE_NONE;
  if (st == S_R) return WIFI_DEADLINE_RETRY;
  return WIFI_DEADLINE_NONE;
}

static void run_table(bool autoReconnect) {
  const wifi_fsm_settings_t* s = autoReconnect ? &on : &off;
  const uint32_t deadline = 100000u;
  char msg[96];
  for (size_t i = 0; i < sizeof(kTable) / sizeof(kTable[0]); i++) {
    const row_t* r = &kTable[i];
    force(r->from, r->from == S_G, natural_deadline(r->from, autoReconnect), deadline);
    uint32_t now = (r->ev == WIFI_FSM_EV_TICK && !r->due) ? deadline - 1u : deadline;
    wifi_fsm_out_t o = step(s, r->ev, now);
    snprintf(msg, sizeof(msg), "%s + %s%s (auto-reconnect %s)", wifi_fsm_state_name(r->from),
             wifi_fsm_event_name(r->ev), r->due ? " due" : "", autoReconnect ? "on" : "off");
    TEST_ASSERT_EQUAL_HEX8_MESSAGE(autoReconnect ? r->actionsOn : r->actionsOff, o.actions, msg);
    TEST_ASSERT_EQUAL_MESSAGE(autoReconnect ? r->toOn : r->toOff, f.state, msg);
    TEST_ASSERT_EQUAL_MESSAGE(f.state == S_G, f.upAnnounced, msg);
    // every state that waits has its own deadline, the others none
    TEST_ASSERT_EQUAL_MESSAGE(natural_deadline(f.state, autoReconnect), f.deadlineKind, msg);
  }
}

void test_every_state_and_event_auto_reconnect_on(void) { run_table(true); }
void test_every_state_and_event_auto_reconnect_off(void) { run_table(false); }

void test_corrupt_state_recovers_like_a_failure(void) {
  // auto-reconnect on: DOWN owed, attempt ended, retry scheduled
  force((connection_state_t)99, true, WIFI_DEADLINE_RETRY, 5);
  wifi_fsm_out_t o = step(&on, WIFI_FSM_EV_GOT_IP, 0);
  TEST_ASSERT_EQUAL_HEX8(WIFI_ACT_POST_DOWN | WIFI_ACT_DISCONNECT, o.actions);
  TEST_ASSERT_EQUAL(WIFI_LOG_RECOVERED, o.log);
  assert_state(WIFI_CONNECTION_STATE_RETRY_WAIT, WIFI_DEADLINE_RETRY, RETRY_MS);
  // through TICK too
  force((connection_state_t)99, false, WIFI_DEADLINE_NONE, 0);
  o = step(&on, WIFI_FSM_EV_TICK, 50);
  TEST_ASSERT_EQUAL_HEX8(WIFI_ACT_DISCONNECT, o.actions);
  assert_state(WIFI_CONNECTION_STATE_RETRY_WAIT, WIFI_DEADLINE_RETRY, 50 + RETRY_MS);
  // auto-reconnect off: IDLE
  force((connection_state_t)99, true, WIFI_DEADLINE_RETRY, 5);
  o = step(&off, WIFI_FSM_EV_LOST_IP, 0);
  TEST_ASSERT_EQUAL_HEX8(WIFI_ACT_POST_DOWN | WIFI_ACT_DISCONNECT, o.actions);
  assert_state(WIFI_CONNECTION_STATE_IDLE, WIFI_DEADLINE_NONE, 0);
  // STOP still stops
  force((connection_state_t)99, false, WIFI_DEADLINE_NONE, 0);
  TEST_ASSERT_EQUAL_HEX8(WIFI_ACT_STA_OFF, step(&on, WIFI_FSM_EV_STOP, 0).actions);
  TEST_ASSERT_EQUAL(WIFI_CONNECTION_STATE_IDLE, f.state);
}

/* ------------------------------------------------------------ begin failure log rate */

void test_begin_failure_reported_first_then_once_a_minute(void) {
  uint32_t t = 1000;
  int reported = 0, quiet = 0;
  step(&on, WIFI_FSM_EV_START, t);
  wifi_fsm_out_t o = step(&on, WIFI_FSM_EV_BEGIN_FAILED, t);
  TEST_ASSERT_EQUAL(WIFI_LOG_BEGIN_FAILED_RETRY, o.log);  // the first one always
  // 20 s retry: 30 more failures over 10 minutes
  for (int i = 0; i < 30; i++) {
    t += RETRY_MS;
    o = step(&on, WIFI_FSM_EV_TICK, t);
    TEST_ASSERT_EQUAL_HEX8(WIFI_ACT_BEGIN, o.actions);
    TEST_ASSERT_EQUAL(WIFI_LOG_RECONNECTING_QUIET, o.log);
    o = step(&on, WIFI_FSM_EV_BEGIN_FAILED, t);
    if (o.log == WIFI_LOG_BEGIN_FAILED_RETRY) reported++;
    else if (o.log == WIFI_LOG_BEGIN_FAILED_QUIET) quiet++;
    else TEST_FAIL_MESSAGE("unexpected log");
  }
  TEST_ASSERT_EQUAL(10, reported);  // at 60, 120 ... 600 s
  TEST_ASSERT_EQUAL(20, quiet);
  TEST_ASSERT_EQUAL_UINT32(31, f.beginFailures);
}

void test_begin_failure_log_rate_across_millis_wrap(void) {
  uint32_t t = 0xFFFFFFFFu - 30000u;
  step(&on, WIFI_FSM_EV_START, t);
  TEST_ASSERT_EQUAL(WIFI_LOG_BEGIN_FAILED_RETRY, step(&on, WIFI_FSM_EV_BEGIN_FAILED, t).log);
  t += RETRY_MS;
  step(&on, WIFI_FSM_EV_TICK, t);
  TEST_ASSERT_EQUAL(WIFI_LOG_BEGIN_FAILED_QUIET, step(&on, WIFI_FSM_EV_BEGIN_FAILED, t).log);
  t += 2u * RETRY_MS;  // 60 s after the first, past the wrap
  step(&on, WIFI_FSM_EV_TICK, t);
  TEST_ASSERT_EQUAL(WIFI_LOG_BEGIN_FAILED_RETRY, step(&on, WIFI_FSM_EV_BEGIN_FAILED, t).log);
}

void test_begin_ok_ends_the_failure_run(void) {
  step(&on, WIFI_FSM_EV_START, 0);
  step(&on, WIFI_FSM_EV_BEGIN_FAILED, 0);
  step(&on, WIFI_FSM_EV_TICK, RETRY_MS);
  step(&on, WIFI_FSM_EV_BEGIN_OK, RETRY_MS);
  TEST_ASSERT_EQUAL_UINT32(0, f.beginFailures);
  step(&on, WIFI_FSM_EV_DISCONNECTED, RETRY_MS + 10);
  // retry after an ordinary disconnect is reported at INFO again
  TEST_ASSERT_EQUAL(WIFI_LOG_RECONNECTING, step(&on, WIFI_FSM_EV_TICK, 2u * RETRY_MS + 10).log);
  // a new failure is reported at once
  TEST_ASSERT_EQUAL(WIFI_LOG_BEGIN_FAILED_RETRY,
                    step(&on, WIFI_FSM_EV_BEGIN_FAILED, 2u * RETRY_MS + 10).log);
}

void test_begin_failure_give_up_always_reported(void) {
  step(&off, WIFI_FSM_EV_START, 0);
  TEST_ASSERT_EQUAL(WIFI_LOG_BEGIN_FAILED_GIVE_UP, step(&off, WIFI_FSM_EV_BEGIN_FAILED, 0).log);
  wifi_fsm_init(&f);
  step(&off, WIFI_FSM_EV_START, 10);
  TEST_ASSERT_EQUAL(WIFI_LOG_BEGIN_FAILED_GIVE_UP, step(&off, WIFI_FSM_EV_BEGIN_FAILED, 10).log);
}

/* ------------------------------------------------------------ link check (lost events) */

void test_link_check_lost_disconnect_after_two_readings(void) {
  online(&on, 0);
  TEST_ASSERT_EQUAL(WIFI_FSM_EV_TICK, wifi_fsm_link_check(&f, false, false));
  TEST_ASSERT_EQUAL(WIFI_FSM_EV_DISCONNECTED, wifi_fsm_link_check(&f, false, false));
  wifi_fsm_out_t o = step(&on, WIFI_FSM_EV_DISCONNECTED, 2000);
  TEST_ASSERT_EQUAL_HEX8(WIFI_ACT_POST_DOWN, o.actions);
  assert_state(WIFI_CONNECTION_STATE_RETRY_WAIT, WIFI_DEADLINE_RETRY, 2000 + RETRY_MS);
  // nothing more outside GOT_IP
  for (int i = 0; i < 5; i++) TEST_ASSERT_EQUAL(WIFI_FSM_EV_TICK, wifi_fsm_link_check(&f, false, false));
}

void test_link_check_not_associated_wins_over_ip(void) {
  // the netif may keep its IP for a while after the link is gone
  online(&on, 0);
  wifi_fsm_link_check(&f, false, true);
  TEST_ASSERT_EQUAL(WIFI_FSM_EV_DISCONNECTED, wifi_fsm_link_check(&f, false, true));
}

void test_link_check_lost_ip_when_associated(void) {
  online(&on, 0);
  wifi_fsm_link_check(&f, true, false);
  TEST_ASSERT_EQUAL(WIFI_FSM_EV_LOST_IP, wifi_fsm_link_check(&f, true, false));
  wifi_fsm_out_t o = step(&on, WIFI_FSM_EV_LOST_IP, 2000);
  TEST_ASSERT_EQUAL_HEX8(WIFI_ACT_POST_DOWN, o.actions);
  assert_state(WIFI_CONNECTION_STATE_CONNECTED, WIFI_DEADLINE_CONNECT, 2000 + CONN_MS);
}

void test_link_check_good_reading_resets_count(void) {
  online(&on, 0);
  for (int i = 0; i < 50; i++) {
    TEST_ASSERT_EQUAL(WIFI_FSM_EV_TICK, wifi_fsm_link_check(&f, false, false));
    TEST_ASSERT_EQUAL(WIFI_FSM_EV_TICK, wifi_fsm_link_check(&f, true, true));
  }
  TEST_ASSERT_EQUAL(WIFI_CONNECTION_STATE_GOT_IP, f.state);
}

void test_link_check_fires_again_after_reconnect(void) {
  online(&on, 0);
  wifi_fsm_link_check(&f, false, false);  // one bad reading left over
  step(&on, WIFI_FSM_EV_DISCONNECTED, 100);
  step(&on, WIFI_FSM_EV_GOT_IP, 200);     // back up: the count starts again
  TEST_ASSERT_EQUAL(WIFI_FSM_EV_TICK, wifi_fsm_link_check(&f, false, false));
  TEST_ASSERT_EQUAL(WIFI_FSM_EV_DISCONNECTED, wifi_fsm_link_check(&f, false, false));
}

void test_link_check_idle_connecting_retry_wait_never_fire(void) {
  const connection_state_t states[] = {S_I, S_C, S_R};
  for (size_t i = 0; i < 3; i++) {
    force(states[i], false, natural_deadline(states[i], true), 100);
    for (int k = 0; k < 10; k++) {
      TEST_ASSERT_EQUAL(WIFI_FSM_EV_TICK, wifi_fsm_link_check(&f, false, false));
    }
    for (int k = 0; k < 10; k++) {
      TEST_ASSERT_EQUAL(WIFI_FSM_EV_TICK, wifi_fsm_link_check(&f, true, false));
    }
  }
  TEST_ASSERT_EQUAL(WIFI_FSM_EV_TICK, wifi_fsm_link_check(NULL, false, false));
}

/* CONNECTED: associated without an IP is the normal wait (never a lost
 * link, for both settings); not associated means a DISCONNECTED was lost,
 * which with auto-reconnect off nothing else would ever notice. */
void test_link_check_in_connected(void) {
  for (int k = 0; k < 2; k++) {
    const wifi_fsm_settings_t* s = k == 0 ? &on : &off;
    wifi_fsm_init(&f);
    connecting(s, 0);
    step(s, WIFI_FSM_EV_STA_CONNECTED, 10);
    for (int i = 0; i < 100; i++) {
      TEST_ASSERT_EQUAL(WIFI_FSM_EV_TICK, wifi_fsm_link_check(&f, true, false));
    }
    TEST_ASSERT_EQUAL(WIFI_FSM_EV_TICK, wifi_fsm_link_check(&f, false, false));
    TEST_ASSERT_EQUAL(WIFI_FSM_EV_DISCONNECTED, wifi_fsm_link_check(&f, false, false));
    wifi_fsm_out_t o = step(s, WIFI_FSM_EV_DISCONNECTED, 20);
    TEST_ASSERT_EQUAL_HEX8(0, o.actions);
    TEST_ASSERT_EQUAL(k == 0 ? S_R : S_I, f.state);
  }
}

/* A bad reading left over from GOT_IP does not count in CONNECTED. */
void test_link_check_count_restarts_in_connected(void) {
  online(&off, 0);
  wifi_fsm_link_check(&f, false, false);   // one bad reading in GOT_IP
  step(&off, WIFI_FSM_EV_LOST_IP, 100);    // the real event arrives
  TEST_ASSERT_EQUAL(WIFI_FSM_EV_TICK, wifi_fsm_link_check(&f, false, false));
  TEST_ASSERT_EQUAL(WIFI_FSM_EV_DISCONNECTED, wifi_fsm_link_check(&f, false, false));
}

/* ------------------------------------------------------------ WiFi.begin() result */

#define WL_OK WIFI_FSM_WL_CONNECTED
#define WL_FAIL WIFI_FSM_WL_CONNECT_FAILED
#define WL_IDLE 0
#define WL_DISC 6
#define WL_NOSHIELD 255

typedef struct {
  int ret, before;
  bool assoc, ip;
  uint32_t pwLen;
  wifi_fsm_event_t event;
  bool direct;
  wifi_begin_fail_t fail;
} begin_row_t;

static const begin_row_t kBegin[] = {
  // begin() started the attempt: status() is whatever the last event left
  {WL_DISC,     WL_DISC,     false, false, 10, WIFI_FSM_EV_BEGIN_OK,        false, WIFI_BEGIN_FAIL_NONE},
  {WL_IDLE,     WL_NOSHIELD, false, false, 10, WIFI_FSM_EV_BEGIN_OK,        false, WIFI_BEGIN_FAIL_NONE},
  {WL_NOSHIELD, WL_NOSHIELD, false, false, 0,  WIFI_FSM_EV_BEGIN_OK,        false, WIFI_BEGIN_FAIL_NONE},
  {1,           1,           false, false, 10, WIFI_FSM_EV_BEGIN_OK,        false, WIFI_BEGIN_FAIL_NONE},
  // WL_CONNECTED: ask the driver
  {WL_OK,       WL_OK,       true,  true,  10, WIFI_FSM_EV_BEGIN_CONNECTED, false, WIFI_BEGIN_FAIL_NONE},
  {WL_OK,       WL_OK,       true,  false, 10, WIFI_FSM_EV_BEGIN_OK,        false, WIFI_BEGIN_FAIL_NONE},
  {WL_OK,       WL_OK,       false, true,  10, WIFI_FSM_EV_BEGIN_OK,        true,  WIFI_BEGIN_FAIL_NONE},
  {WL_OK,       WL_OK,       false, false, 10, WIFI_FSM_EV_BEGIN_OK,        true,  WIFI_BEGIN_FAIL_NONE},
  // WL_CONNECT_FAILED: real failure unless the status was already that
  {WL_FAIL,     WL_DISC,     false, false, 10, WIFI_FSM_EV_BEGIN_FAILED,    false, WIFI_BEGIN_FAIL_DRIVER},
  {WL_FAIL,     WL_NOSHIELD, false, false, 0,  WIFI_FSM_EV_BEGIN_FAILED,    false, WIFI_BEGIN_FAIL_DRIVER},
  {WL_FAIL,     WL_OK,       true,  true,  64, WIFI_FSM_EV_BEGIN_FAILED,    false, WIFI_BEGIN_FAIL_DRIVER},
  {WL_FAIL,     WL_DISC,     false, false, 1,  WIFI_FSM_EV_BEGIN_FAILED,    false, WIFI_BEGIN_FAIL_SHORT_PASSWORD},
  {WL_FAIL,     WL_DISC,     false, false, 7,  WIFI_FSM_EV_BEGIN_FAILED,    false, WIFI_BEGIN_FAIL_SHORT_PASSWORD},
  {WL_FAIL,     WL_DISC,     false, false, 8,  WIFI_FSM_EV_BEGIN_FAILED,    false, WIFI_BEGIN_FAIL_DRIVER},
  {WL_FAIL,     WL_FAIL,     false, false, 10, WIFI_FSM_EV_BEGIN_OK,        false, WIFI_BEGIN_FAIL_NONE},
  {WL_FAIL,     WL_FAIL,     false, false, 3,  WIFI_FSM_EV_BEGIN_OK,        false, WIFI_BEGIN_FAIL_NONE},
};

void test_begin_result_table(void) {
  char msg[64];
  for (size_t i = 0; i < sizeof(kBegin) / sizeof(kBegin[0]); i++) {
    const begin_row_t* r = &kBegin[i];
    wifi_begin_decision_t d = wifi_fsm_begin_result(r->ret, r->before, r->assoc, r->ip, r->pwLen);
    snprintf(msg, sizeof(msg), "row %u", (unsigned)i);
    TEST_ASSERT_EQUAL_MESSAGE(r->event, d.event, msg);
    TEST_ASSERT_EQUAL_MESSAGE(r->direct, d.directConnect, msg);
    TEST_ASSERT_EQUAL_MESSAGE(r->fail, d.fail, msg);
  }
}

void test_direct_connect_result(void) {
  wifi_begin_decision_t d = wifi_fsm_direct_connect_result(true);
  TEST_ASSERT_EQUAL(WIFI_FSM_EV_BEGIN_OK, d.event);
  TEST_ASSERT_FALSE(d.directConnect);
  TEST_ASSERT_EQUAL(WIFI_BEGIN_FAIL_NONE, d.fail);
  d = wifi_fsm_direct_connect_result(false);
  TEST_ASSERT_EQUAL(WIFI_FSM_EV_BEGIN_FAILED, d.event);
  TEST_ASSERT_FALSE(d.directConnect);
  TEST_ASSERT_EQUAL(WIFI_BEGIN_FAIL_DIRECT_CONNECT, d.fail);
}

/* ISS-044 end to end: a begin that fails at once, fed through the decision,
 * retries; one that returns a stale WL_CONNECT_FAILED is not counted. */
void test_begin_result_drives_retry(void) {
  step(&on, WIFI_FSM_EV_START, 0);
  wifi_begin_decision_t d = wifi_fsm_begin_result(WL_FAIL, WL_DISC, false, false, 10);
  step(&on, d.event, 0);
  assert_state(WIFI_CONNECTION_STATE_RETRY_WAIT, WIFI_DEADLINE_RETRY, RETRY_MS);
  TEST_ASSERT_EQUAL_HEX8(WIFI_ACT_BEGIN, step(&on, WIFI_FSM_EV_TICK, RETRY_MS).actions);
  d = wifi_fsm_begin_result(WL_FAIL, WL_FAIL, false, false, 10);
  step(&on, d.event, RETRY_MS);
  assert_state(WIFI_CONNECTION_STATE_CONNECTING, WIFI_DEADLINE_CONNECT, RETRY_MS + CONN_MS);
}

void test_begin_fail_texts(void) {
  TEST_ASSERT_NOT_NULL(wifi_fsm_begin_fail_text(WIFI_BEGIN_FAIL_DRIVER));
  TEST_ASSERT_NOT_NULL(strstr(wifi_fsm_begin_fail_text(WIFI_BEGIN_FAIL_SHORT_PASSWORD), "8"));
  TEST_ASSERT_EQUAL_STRING("?", wifi_fsm_begin_fail_text((wifi_begin_fail_t)77));
}

/* ------------------------------------------------------------ long random sequences */

static uint32_t gRng;
static uint32_t rnd(void) {
  gRng = gRng * 1664525u + 1013904223u;
  return gRng >> 8;
}

/* Random STA events, begin results and ticks for a long time. Checks: UP and
 * DOWN alternate starting with UP; upAnnounced matches GOT_IP; BEGIN only on
 * START or (auto-reconnect on) a due retry; deadlines always match the state;
 * after STOP the count of UPs equals the count of DOWNs. */
static void run_flaps(bool autoReconnect, uint32_t seed, uint32_t startNow) {
  const wifi_fsm_settings_t* s = autoReconnect ? &on : &off;
  gRng = seed;
  wifi_fsm_init(&f);
  uint32_t now = startNow;
  int ups = 0, downs = 0, begins = 0, starts = 0;
  bool pendingBegin = false;

  for (int i = 0; i < 20000; i++) {
    wifi_fsm_event_t ev;
    if (pendingBegin) {
      uint32_t r = rnd() % 10;
      ev = r < 6 ? WIFI_FSM_EV_BEGIN_OK : r < 8 ? WIFI_FSM_EV_BEGIN_FAILED : WIFI_FSM_EV_BEGIN_CONNECTED;
      pendingBegin = false;
    } else {
      uint32_t r = rnd() % 100;
      if (r < 33) { now += rnd() % 3000u; ev = WIFI_FSM_EV_TICK; }
      else if (r < 40) {  // the adapter's link check with a random level
        bool assoc = (rnd() % 3) != 0;
        bool ip = (rnd() % 3) != 0;
        ev = wifi_fsm_link_check(&f, assoc, ip);
      }
      else if (r < 55) ev = WIFI_FSM_EV_STA_CONNECTED;
      else if (r < 70) ev = WIFI_FSM_EV_GOT_IP;
      else if (r < 80) ev = WIFI_FSM_EV_LOST_IP;
      else if (r < 97) ev = WIFI_FSM_EV_DISCONNECTED;
      else if (r < 99) { ev = WIFI_FSM_EV_START; }
      else ev = WIFI_FSM_EV_STOP;
    }
    connection_state_t before = f.state;
    bool dueBefore = wifi_fsm_deadline_due(&f, now);
    wifi_fsm_out_t o = step(s, ev, now);

    if (o.actions & WIFI_ACT_POST_DOWN) {
      downs++;
      TEST_ASSERT_EQUAL_MESSAGE(ups, downs, "DOWN without a preceding UP");
    }
    if (o.actions & WIFI_ACT_POST_UP) {
      ups++;
      TEST_ASSERT_EQUAL_MESSAGE(downs + 1, ups, "two UPs without a DOWN");
    }
    if (o.actions & WIFI_ACT_BEGIN) {
      begins++;
      TEST_ASSERT_TRUE_MESSAGE((ev == WIFI_FSM_EV_START && before == S_I) ||
                                   (autoReconnect && ev == WIFI_FSM_EV_TICK && before == S_R && dueBefore),
                               "BEGIN outside START / a due retry");
      TEST_ASSERT_FALSE(o.actions & (WIFI_ACT_DISCONNECT | WIFI_ACT_STA_OFF));
      pendingBegin = true;
    }
    if (ev == WIFI_FSM_EV_START && before == S_I) starts++;
    TEST_ASSERT_EQUAL(f.state == S_G, f.upAnnounced);
    TEST_ASSERT_EQUAL(natural_deadline(f.state, autoReconnect), f.deadlineKind);
    if (!autoReconnect) {
      TEST_ASSERT_NOT_EQUAL(S_R, f.state);
      // off: only the association limit disconnects; CONNECTED waits for DHCP
      if (o.actions & WIFI_ACT_DISCONNECT) {
        TEST_ASSERT_EQUAL_MESSAGE(S_C, before, "auto-reconnect off disconnected outside CONNECTING");
      }
    }
  }
  step(s, WIFI_FSM_EV_STOP, now);
  if (f.upAnnounced) TEST_FAIL_MESSAGE("still announced after STOP");
  // count the final DOWN of the stop, if any, through the pairing invariant
  TEST_ASSERT_TRUE(ups == downs || ups == downs + 1);
  TEST_ASSERT_TRUE(begins >= starts);
  if (!autoReconnect) TEST_ASSERT_EQUAL(starts, begins);
}

void test_flaps_never_unpaired_auto_reconnect_on(void) {
  run_flaps(true, 12345u, 0);
  run_flaps(true, 777u, 0xFFFF0000u);  // crosses the millis() wrap
}

void test_flaps_never_unpaired_auto_reconnect_off(void) {
  run_flaps(false, 4242u, 0);
  run_flaps(false, 99u, 0xFFFFF000u);
}

/* A flapping access point with auto-reconnect on keeps recovering. */
void test_flapping_access_point_recovers_each_time(void) {
  uint32_t t = 0;
  int ups = 0, downs = 0;
  connecting(&on, t);
  for (int i = 0; i < 100; i++) {
    t += 100;
    step(&on, WIFI_FSM_EV_STA_CONNECTED, t);
    wifi_fsm_out_t o = step(&on, WIFI_FSM_EV_GOT_IP, t + 50);
    if (o.actions & WIFI_ACT_POST_UP) ups++;
    o = step(&on, WIFI_FSM_EV_DISCONNECTED, t + 5000);
    if (o.actions & WIFI_ACT_POST_DOWN) downs++;
    t += 5000 + RETRY_MS;
    o = step(&on, WIFI_FSM_EV_TICK, t);
    TEST_ASSERT_EQUAL_HEX8(WIFI_ACT_BEGIN, o.actions);
    step(&on, WIFI_FSM_EV_BEGIN_OK, t);
  }
  TEST_ASSERT_EQUAL(100, ups);
  TEST_ASSERT_EQUAL(100, downs);
}

void test_names_never_null(void) {
  TEST_ASSERT_EQUAL_STRING("GOT_IP", wifi_fsm_state_name(S_G));
  TEST_ASSERT_EQUAL_STRING("?", wifi_fsm_state_name((connection_state_t)1));
  TEST_ASSERT_EQUAL_STRING("BEGIN_FAILED", wifi_fsm_event_name(WIFI_FSM_EV_BEGIN_FAILED));
  TEST_ASSERT_EQUAL_STRING("?", wifi_fsm_event_name((wifi_fsm_event_t)1));
}

void test_enum_values_unchanged(void) {
  TEST_ASSERT_EQUAL(150, WIFI_CONNECTION_STATE_IDLE);
  TEST_ASSERT_EQUAL(151, WIFI_CONNECTION_STATE_CONNECTING);
  TEST_ASSERT_EQUAL(152, WIFI_CONNECTION_STATE_CONNECTED);
  TEST_ASSERT_EQUAL(153, WIFI_CONNECTION_STATE_RETRY_WAIT);
  TEST_ASSERT_EQUAL(154, WIFI_CONNECTION_STATE_GOT_IP);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_init_is_idle_nothing_announced);
  RUN_TEST(test_null_arguments_do_nothing);
  RUN_TEST(test_start_begins_with_connect_deadline);
  RUN_TEST(test_start_begins_with_auto_reconnect_off_too);
  RUN_TEST(test_empty_ssid_start_never_begins);
  RUN_TEST(test_empty_ssid_ignores_sta_events);
  RUN_TEST(test_ssid_empty_helper);
  RUN_TEST(test_begin_failed_schedules_retry_when_on);
  RUN_TEST(test_begin_failed_repeatedly_keeps_retrying);
  RUN_TEST(test_begin_failed_gives_up_when_off);
  RUN_TEST(test_begin_ok_keeps_connecting);
  RUN_TEST(test_begin_already_connected_announces_up);
  RUN_TEST(test_begin_results_ignored_outside_connecting);
  RUN_TEST(test_connect_limit_in_connecting_retries_when_on);
  RUN_TEST(test_connect_limit_in_connecting_gives_up_when_off);
  RUN_TEST(test_connect_limit_restarts_on_association);
  RUN_TEST(test_connect_limit_in_connected_without_ip_when_on);
  RUN_TEST(test_connected_without_ip_waits_indefinitely_when_off);
  RUN_TEST(test_connecting_limit_still_applies_when_off);
  RUN_TEST(test_lost_ip_waits_for_dhcp_ten_minutes_when_off);
  RUN_TEST(test_lost_ip_then_dhcp_silent_when_on_still_retries);
  RUN_TEST(test_deadline_late_tick_still_fires);
  RUN_TEST(test_deadline_fires_once);
  RUN_TEST(test_millis_wrap_connect_deadline);
  RUN_TEST(test_millis_wrap_retry_deadline);
  RUN_TEST(test_retry_delay_clamped);
  RUN_TEST(test_retry_delay_zero_is_due_on_next_tick);
  RUN_TEST(test_tick_without_deadline_does_nothing);
  RUN_TEST(test_stray_deadline_in_idle_or_got_ip_is_dropped);
  RUN_TEST(test_waiting_state_without_its_deadline_recovers);
  RUN_TEST(test_got_ip_in_retry_wait_posts_up_once);
  RUN_TEST(test_got_ip_in_connecting_posts_up_once);
  RUN_TEST(test_got_ip_in_connected_posts_up);
  RUN_TEST(test_sta_connected_in_retry_wait_cancels_retry);
  RUN_TEST(test_lost_ip_posts_down_and_waits_for_dhcp);
  RUN_TEST(test_lost_ip_then_dhcp_silent_hits_connect_limit);
  RUN_TEST(test_disconnected_in_got_ip_retries_when_on);
  RUN_TEST(test_disconnected_in_got_ip_goes_idle_when_off);
  RUN_TEST(test_disconnected_while_connecting_or_associated_when_off);
  RUN_TEST(test_disconnected_while_connecting_or_associated_when_on);
  RUN_TEST(test_disconnected_in_retry_wait_keeps_deadline);
  RUN_TEST(test_idle_given_up_reports_link_that_comes_up);
  RUN_TEST(test_idle_given_up_got_ip_directly);
  RUN_TEST(test_idle_associated_without_ip_when_off_never_begins);
  RUN_TEST(test_stop_in_got_ip_posts_down_and_switches_sta_off);
  RUN_TEST(test_stop_without_ip_only_switches_sta_off);
  RUN_TEST(test_stop_then_start_again);
  RUN_TEST(test_every_state_and_event_auto_reconnect_on);
  RUN_TEST(test_every_state_and_event_auto_reconnect_off);
  RUN_TEST(test_corrupt_state_recovers_like_a_failure);
  RUN_TEST(test_begin_failure_reported_first_then_once_a_minute);
  RUN_TEST(test_begin_failure_log_rate_across_millis_wrap);
  RUN_TEST(test_begin_ok_ends_the_failure_run);
  RUN_TEST(test_begin_failure_give_up_always_reported);
  RUN_TEST(test_link_check_lost_disconnect_after_two_readings);
  RUN_TEST(test_link_check_not_associated_wins_over_ip);
  RUN_TEST(test_link_check_lost_ip_when_associated);
  RUN_TEST(test_link_check_good_reading_resets_count);
  RUN_TEST(test_link_check_fires_again_after_reconnect);
  RUN_TEST(test_link_check_idle_connecting_retry_wait_never_fire);
  RUN_TEST(test_link_check_in_connected);
  RUN_TEST(test_link_check_count_restarts_in_connected);
  RUN_TEST(test_begin_result_table);
  RUN_TEST(test_direct_connect_result);
  RUN_TEST(test_begin_result_drives_retry);
  RUN_TEST(test_begin_fail_texts);
  RUN_TEST(test_flaps_never_unpaired_auto_reconnect_on);
  RUN_TEST(test_flaps_never_unpaired_auto_reconnect_off);
  RUN_TEST(test_flapping_access_point_recovers_each_time);
  RUN_TEST(test_names_never_null);
  RUN_TEST(test_enum_values_unchanged);
  return UNITY_END();
}
