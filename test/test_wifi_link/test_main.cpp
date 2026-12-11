// Host-side tests for the published Wi-Fi link: state, "network up" level and
// GOT_IP generation (ISS-040), alone and driven by the state machine the way
// wifi_service.cpp drives it.
// Run with:  pio test -e native -f test_wifi_link

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unity.h>

#include "wifi_fsm.h"
#include "wifi_link.h"

#define RETRY_MS 20000u
#define CONN_MS WIFI_CONNECT_TIMEOUT_MS

#define S_I WIFI_CONNECTION_STATE_IDLE
#define S_C WIFI_CONNECTION_STATE_CONNECTING
#define S_A WIFI_CONNECTION_STATE_CONNECTED
#define S_R WIFI_CONNECTION_STATE_RETRY_WAIT
#define S_G WIFI_CONNECTION_STATE_GOT_IP

static wifi_fsm_t f;
static wifi_link_t gLink;
static wifi_fsm_settings_t on;
static wifi_fsm_settings_t off;
static uint32_t ups, downs;  // posts the adapter would make

void setUp(void) {
  wifi_fsm_init(&f);
  wifi_link_t z = WIFI_LINK_INIT;
  gLink = z;
  on = wifi_fsm_settings(true, true, RETRY_MS, CONN_MS);
  off = wifi_fsm_settings(true, false, RETRY_MS, CONN_MS);
  ups = downs = 0;
}
void tearDown(void) {}

/* ------------------------------------------------------------ adapter model */

/* What wifi_step() does: FSM step, publish (before the posts), count the
 * posts, and feed `beginResult` back when the step asks for WiFi.begin(). */
static wifi_fsm_out_t adapter_step(const wifi_fsm_settings_t* s, wifi_fsm_event_t ev, uint32_t now,
                                   wifi_fsm_event_t beginResult) {
  wifi_fsm_out_t o = wifi_fsm_step(&f, s, ev, now);
  wifi_link_publish(&gLink, f.state, o.actions);
  if (o.actions & WIFI_ACT_POST_DOWN) downs++;
  if (o.actions & WIFI_ACT_BEGIN) adapter_step(s, beginResult, now, WIFI_FSM_EV_BEGIN_OK);
  if (o.actions & WIFI_ACT_POST_UP) ups++;
  return o;
}

static wifi_fsm_out_t ev(const wifi_fsm_settings_t* s, wifi_fsm_event_t e, uint32_t now) {
  return adapter_step(s, e, now, WIFI_FSM_EV_BEGIN_OK);
}

static void assert_link_matches_fsm(const char* msg) {
  TEST_ASSERT_EQUAL_MESSAGE(f.state, gLink.state, msg);
  TEST_ASSERT_EQUAL_MESSAGE(f.state == S_G, gLink.up, msg);
  TEST_ASSERT_EQUAL_MESSAGE(f.upAnnounced, gLink.up, msg);
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(ups, gLink.gotIpCount, msg);
}

/* START, associated, GOT_IP. */
static void online(const wifi_fsm_settings_t* s, uint32_t now) {
  ev(s, WIFI_FSM_EV_START, now);
  ev(s, WIFI_FSM_EV_STA_CONNECTED, now);
  ev(s, WIFI_FSM_EV_GOT_IP, now);
  TEST_ASSERT_EQUAL(S_G, f.state);
  TEST_ASSERT_TRUE(gLink.up);
}

/* ------------------------------------------------------------ helper alone */

void test_init_is_idle_down_count_zero(void) {
  wifi_link_t l = WIFI_LINK_INIT;
  TEST_ASSERT_EQUAL(S_I, l.state);
  TEST_ASSERT_FALSE(l.up);
  TEST_ASSERT_EQUAL_UINT32(0, l.gotIpCount);
}

void test_null_link_is_ignored(void) {
  wifi_link_publish(NULL, S_G, WIFI_ACT_POST_UP);
  TEST_ASSERT_FALSE(wifi_link_reset(NULL));
}

void test_post_up_sets_up_and_counts(void) {
  wifi_link_publish(&gLink, S_G, WIFI_ACT_POST_UP);
  TEST_ASSERT_EQUAL(S_G, gLink.state);
  TEST_ASSERT_TRUE(gLink.up);
  TEST_ASSERT_EQUAL_UINT32(1, gLink.gotIpCount);
}

void test_post_down_clears_up_keeps_count(void) {
  wifi_link_publish(&gLink, S_G, WIFI_ACT_POST_UP);
  wifi_link_publish(&gLink, S_R, WIFI_ACT_POST_DOWN);
  TEST_ASSERT_EQUAL(S_R, gLink.state);
  TEST_ASSERT_FALSE(gLink.up);
  TEST_ASSERT_EQUAL_UINT32(1, gLink.gotIpCount);
}

void test_other_actions_only_set_state(void) {
  wifi_link_publish(&gLink, S_G, WIFI_ACT_POST_UP);
  wifi_link_publish(&gLink, S_G, (uint8_t)(WIFI_ACT_DISCONNECT | WIFI_ACT_STA_OFF | WIFI_ACT_BEGIN));
  TEST_ASSERT_TRUE(gLink.up);
  TEST_ASSERT_EQUAL_UINT32(1, gLink.gotIpCount);
  wifi_link_publish(&gLink, S_C, 0);
  TEST_ASSERT_EQUAL(S_C, gLink.state);
  TEST_ASSERT_TRUE(gLink.up);  // follows the announcements, not the state
}

void test_every_up_counts_even_without_down_between(void) {
  // the counter changes iff a NETWORK_UP is announced
  wifi_link_publish(&gLink, S_G, WIFI_ACT_POST_UP);
  wifi_link_publish(&gLink, S_G, WIFI_ACT_POST_UP);
  TEST_ASSERT_EQUAL_UINT32(2, gLink.gotIpCount);
}

void test_down_then_up_in_one_publish(void) {
  wifi_link_publish(&gLink, S_G, (uint8_t)(WIFI_ACT_POST_DOWN | WIFI_ACT_POST_UP));
  TEST_ASSERT_TRUE(gLink.up);
  TEST_ASSERT_EQUAL_UINT32(1, gLink.gotIpCount);
}

void test_count_wraps(void) {
  gLink.gotIpCount = 0xFFFFFFFFu;
  wifi_link_publish(&gLink, S_G, WIFI_ACT_POST_UP);
  TEST_ASSERT_EQUAL_UINT32(0, gLink.gotIpCount);
  TEST_ASSERT_TRUE(gLink.up);
}

void test_reset_clears_level_keeps_count(void) {
  wifi_link_publish(&gLink, S_G, WIFI_ACT_POST_UP);
  TEST_ASSERT_TRUE(wifi_link_reset(&gLink));
  TEST_ASSERT_EQUAL(S_I, gLink.state);
  TEST_ASSERT_FALSE(gLink.up);
  TEST_ASSERT_EQUAL_UINT32(1, gLink.gotIpCount);
  TEST_ASSERT_FALSE(wifi_link_reset(&gLink));
}

/* ------------------------------------------------------------ with the FSM */

/* Every state x event x setting, from a consistent state: entering GOT_IP
 * coincides with POST_UP, leaving it with POST_DOWN, and the published link
 * matches the FSM afterwards. */
static void run_all(bool autoReconnect) {
  const wifi_fsm_settings_t* s = autoReconnect ? &on : &off;
  const connection_state_t states[] = {S_I, S_C, S_A, S_R, S_G};
  char msg[96];
  for (size_t i = 0; i < sizeof(states) / sizeof(states[0]); i++) {
    for (int e = WIFI_FSM_EV_START; e <= WIFI_FSM_EV_STOP; e++) {
      for (int due = 0; due < 2; due++) {
        connection_state_t from = states[i];
        wifi_fsm_init(&f);
        f.state = from;
        f.upAnnounced = from == S_G;
        f.deadlineKind = from == S_C || (from == S_A && autoReconnect) ? WIFI_DEADLINE_CONNECT
                         : from == S_R                                  ? WIFI_DEADLINE_RETRY
                                                                         : WIFI_DEADLINE_NONE;
        f.deadlineMs = 1000u;
        gLink.state = from;
        gLink.up = from == S_G;
        gLink.gotIpCount = 7;
        uint32_t now = due ? 1000u : 999u;

        wifi_fsm_out_t o = wifi_fsm_step(&f, s, (wifi_fsm_event_t)e, now);
        wifi_link_publish(&gLink, f.state, o.actions);

        snprintf(msg, sizeof(msg), "%s + %s%s (auto-reconnect %s)", wifi_fsm_state_name(from),
                 wifi_fsm_event_name((wifi_fsm_event_t)e), due ? " due" : "",
                 autoReconnect ? "on" : "off");
        bool entered = from != S_G && f.state == S_G;
        bool left = from == S_G && f.state != S_G;
        TEST_ASSERT_EQUAL_MESSAGE(entered, (o.actions & WIFI_ACT_POST_UP) != 0, msg);
        TEST_ASSERT_EQUAL_MESSAGE(left, (o.actions & WIFI_ACT_POST_DOWN) != 0, msg);
        TEST_ASSERT_EQUAL_MESSAGE(f.state, gLink.state, msg);
        TEST_ASSERT_EQUAL_MESSAGE(f.state == S_G, gLink.up, msg);
        TEST_ASSERT_EQUAL_UINT32_MESSAGE(entered ? 8u : 7u, gLink.gotIpCount, msg);
      }
    }
  }
}

void test_up_and_down_coincide_with_got_ip_auto_reconnect_on(void) { run_all(true); }
void test_up_and_down_coincide_with_got_ip_auto_reconnect_off(void) { run_all(false); }

/* "GOT_IP always left on DISCONNECTED" (ISS-040), and on LOST_IP and STOP,
 * for both settings. */
static void leaves_got_ip(const wifi_fsm_settings_t* s, wifi_fsm_event_t e, connection_state_t want) {
  setUp();
  online(s, 0);
  uint32_t before = gLink.gotIpCount;
  wifi_fsm_out_t o = ev(s, e, 100);
  char msg[64];
  snprintf(msg, sizeof(msg), "%s (auto-reconnect %s)", wifi_fsm_event_name(e),
           s->autoReconnect ? "on" : "off");
  TEST_ASSERT_EQUAL_HEX8_MESSAGE(WIFI_ACT_POST_DOWN, o.actions & WIFI_ACT_POST_DOWN, msg);
  TEST_ASSERT_EQUAL_MESSAGE(want, f.state, msg);
  TEST_ASSERT_EQUAL_MESSAGE(want, gLink.state, msg);
  TEST_ASSERT_FALSE_MESSAGE(gLink.up, msg);
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(before, gLink.gotIpCount, msg);
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(1, downs, msg);
}

void test_disconnected_lost_ip_stop_leave_got_ip(void) {
  leaves_got_ip(&on, WIFI_FSM_EV_DISCONNECTED, S_R);
  leaves_got_ip(&off, WIFI_FSM_EV_DISCONNECTED, S_I);
  leaves_got_ip(&on, WIFI_FSM_EV_LOST_IP, S_A);
  leaves_got_ip(&off, WIFI_FSM_EV_LOST_IP, S_A);
  leaves_got_ip(&on, WIFI_FSM_EV_STOP, S_I);
  leaves_got_ip(&off, WIFI_FSM_EV_STOP, S_I);
}

/* A DISCONNECTED / LOST_IP lost to a full queue: the link check synthesizes
 * it, and the link goes down the same way. */
static void link_check_leaves_got_ip(const wifi_fsm_settings_t* s, bool associated,
                                     connection_state_t want) {
  setUp();
  online(s, 0);
  wifi_fsm_event_t lost = wifi_fsm_link_check(&f, associated, false);
  TEST_ASSERT_EQUAL(WIFI_FSM_EV_TICK, lost);  // one bad reading is not enough
  lost = wifi_fsm_link_check(&f, associated, false);
  TEST_ASSERT_EQUAL(associated ? WIFI_FSM_EV_LOST_IP : WIFI_FSM_EV_DISCONNECTED, lost);
  ev(s, lost, 2000);
  TEST_ASSERT_EQUAL(want, f.state);
  TEST_ASSERT_FALSE(gLink.up);
  TEST_ASSERT_EQUAL_UINT32(1, downs);
  assert_link_matches_fsm("link check");
}

void test_link_check_loss_leaves_got_ip(void) {
  link_check_leaves_got_ip(&on, false, S_R);
  link_check_leaves_got_ip(&off, false, S_I);
  link_check_leaves_got_ip(&on, true, S_A);
  link_check_leaves_got_ip(&off, true, S_A);
}

/* Corrupted FSM memory: the recovery posts the owed DOWN, which clears up. */
void test_recovery_clears_up(void) {
  online(&on, 0);
  f.state = (connection_state_t)99;
  wifi_fsm_out_t o = ev(&on, WIFI_FSM_EV_TICK, 50);
  TEST_ASSERT_TRUE(o.actions & WIFI_ACT_POST_DOWN);
  TEST_ASSERT_EQUAL(S_R, gLink.state);
  TEST_ASSERT_FALSE(gLink.up);
  TEST_ASSERT_EQUAL_UINT32(1, gLink.gotIpCount);
}

/* BEGIN_CONNECTED (begin found a link with an IP) is fed back inside the same
 * adapter step: one UP, one count. */
void test_begin_already_connected_counts_once(void) {
  adapter_step(&on, WIFI_FSM_EV_START, 0, WIFI_FSM_EV_BEGIN_CONNECTED);
  TEST_ASSERT_EQUAL(S_G, f.state);
  TEST_ASSERT_TRUE(gLink.up);
  TEST_ASSERT_EQUAL_UINT32(1, gLink.gotIpCount);
  assert_link_matches_fsm("begin connected");
}

/* A missed DOWN+UP pair: the reader only sees the counter change. */
void test_counter_shows_renewal_when_events_are_missed(void) {
  online(&on, 0);
  uint32_t seen = gLink.gotIpCount;
  ev(&on, WIFI_FSM_EV_DISCONNECTED, 100);
  ev(&on, WIFI_FSM_EV_STA_CONNECTED, 200);
  ev(&on, WIFI_FSM_EV_GOT_IP, 300);
  TEST_ASSERT_TRUE(gLink.up);              // same level as before ...
  TEST_ASSERT_NOT_EQUAL(seen, gLink.gotIpCount);  // ... but a new link
}

/* wifi_stop() + wifi_start(): STOP posts DOWN, the start reset finds nothing
 * up, and the next GOT_IP is a new generation. */
void test_stop_start_keeps_counting(void) {
  online(&off, 0);
  ev(&off, WIFI_FSM_EV_STOP, 10);
  wifi_fsm_init(&f);
  TEST_ASSERT_FALSE(wifi_link_reset(&gLink));
  TEST_ASSERT_EQUAL_UINT32(1, gLink.gotIpCount);
  online(&off, 20);
  TEST_ASSERT_EQUAL_UINT32(2, gLink.gotIpCount);
  assert_link_matches_fsm("restart");
}

/* Random event sequences: the published link always matches the FSM and the
 * counter equals the number of UP posts. */
static uint32_t gRng;
static uint32_t rnd(void) {
  gRng = gRng * 1664525u + 1013904223u;
  return gRng >> 8;
}

static void run_random(bool autoReconnect, uint32_t seed) {
  const wifi_fsm_settings_t* s = autoReconnect ? &on : &off;
  const wifi_fsm_event_t events[] = {WIFI_FSM_EV_START,        WIFI_FSM_EV_STA_CONNECTED,
                                     WIFI_FSM_EV_GOT_IP,       WIFI_FSM_EV_LOST_IP,
                                     WIFI_FSM_EV_DISCONNECTED, WIFI_FSM_EV_TICK,
                                     WIFI_FSM_EV_STOP};
  const wifi_fsm_event_t results[] = {WIFI_FSM_EV_BEGIN_OK, WIFI_FSM_EV_BEGIN_CONNECTED,
                                      WIFI_FSM_EV_BEGIN_FAILED};
  setUp();
  gRng = seed;
  uint32_t now = 0xFFFF0000u;  // crosses the millis() wrap
  char msg[48];
  for (int i = 0; i < 20000; i++) {
    now += rnd() % 5000u;
    wifi_fsm_event_t e = events[rnd() % (sizeof(events) / sizeof(events[0]))];
    if (e == WIFI_FSM_EV_STOP && (rnd() % 8u) != 0) e = WIFI_FSM_EV_TICK;  // rare
    adapter_step(s, e, now, results[rnd() % 3u]);
    if (f.state == S_G || f.state == S_A) {
      wifi_fsm_event_t lost = wifi_fsm_link_check(&f, (rnd() % 4u) != 0, (rnd() % 4u) != 0);
      if (lost != WIFI_FSM_EV_TICK) ev(s, lost, now);
    }
    snprintf(msg, sizeof(msg), "step %d seed %lu", i, (unsigned long)seed);
    assert_link_matches_fsm(msg);
    TEST_ASSERT_TRUE_MESSAGE(ups - downs <= 1u, msg);
  }
  TEST_ASSERT_TRUE(ups > 10u);  // the walk really went online repeatedly
}

void test_random_walk_link_matches_fsm_auto_reconnect_on(void) {
  run_random(true, 1u);
  run_random(true, 12345u);
}
void test_random_walk_link_matches_fsm_auto_reconnect_off(void) {
  run_random(false, 2u);
  run_random(false, 54321u);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_init_is_idle_down_count_zero);
  RUN_TEST(test_null_link_is_ignored);
  RUN_TEST(test_post_up_sets_up_and_counts);
  RUN_TEST(test_post_down_clears_up_keeps_count);
  RUN_TEST(test_other_actions_only_set_state);
  RUN_TEST(test_every_up_counts_even_without_down_between);
  RUN_TEST(test_down_then_up_in_one_publish);
  RUN_TEST(test_count_wraps);
  RUN_TEST(test_reset_clears_level_keeps_count);
  RUN_TEST(test_up_and_down_coincide_with_got_ip_auto_reconnect_on);
  RUN_TEST(test_up_and_down_coincide_with_got_ip_auto_reconnect_off);
  RUN_TEST(test_disconnected_lost_ip_stop_leave_got_ip);
  RUN_TEST(test_link_check_loss_leaves_got_ip);
  RUN_TEST(test_recovery_clears_up);
  RUN_TEST(test_begin_already_connected_counts_once);
  RUN_TEST(test_counter_shows_renewal_when_events_are_missed);
  RUN_TEST(test_stop_start_keeps_counting);
  RUN_TEST(test_random_walk_link_matches_fsm_auto_reconnect_on);
  RUN_TEST(test_random_walk_link_matches_fsm_auto_reconnect_off);
  return UNITY_END();
}
