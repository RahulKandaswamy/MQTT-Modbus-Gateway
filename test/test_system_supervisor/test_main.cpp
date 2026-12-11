// Host-side tests for the service supervisor decisions (system_supervisor_plan,
// ISS-006 step 4): facts read from the link getters once per pass (ISS-040),
// the reconcile plan, failure handling and whole flap sequences against fake
// services.
// Run with:  pio test -e native -f test_system_supervisor

#include <stdio.h>
#include <string.h>
#include <unity.h>

#include "system_supervisor_plan.h"

// ------------------------------------------------------------ fake services

typedef struct {
  supervisor_mod_state_t state;
  sys_status_t startResult;  // returned by every start
  int stopFailuresLeft;      // stops that time out before one succeeds
  int starts;                // successful starts
  int stops;                 // successful stops
  int calls;
} fake_svc_t;

static fake_svc_t gFake[SUPERVISOR_SVC_COUNT];
static char gCalls[512];      // "-pub -sub -mqtt +mqtt " (failed calls marked with !)
static int gViolations;       // start while alive / pub-sub start without running mqtt
static int gReports[5];       // per supervisor_report_kind_t
static supervisor_report_t gLastFailed;
static supervisor_report_t gLastRecovered;
static supervisor_service_id_t gLastUnavailable;
static int gRetryStopActions; // ACTION reports with reason RETRY_STOP
static bool gConnectOnMqttStart; // fake mqtt start connects the broker (live links change)
static supervisor_action_t gActions[8]; // ACTION reports of the last pass()
static int gActionCount;
static int gReads;               // io->read_facts calls
static supervisor_facts_t gLastReportedFacts; // facts of the last FACTS report

// Live link state, as mqtt_get_link() / wifi_get_link() report it at this
// moment. The pass reads it through io->read_facts; events are not modelled
// (they only wake the supervisor task, which the pure layer has no part in).
static supervisor_facts_t gFacts;

typedef enum { EV_NETWORK_UP, EV_NETWORK_DOWN, EV_MQTT_CONNECTED, EV_MQTT_DISCONNECTED } link_event_t;

// What the network / mqtt modules do to their getters when they announce an
// event: UP/CONNECTED set the level and count +1, DOWN/DISCONNECTED clear the
// level. Whether the event itself then reaches the supervisor does not matter.
static void ev(link_event_t e) {
  switch (e) {
    case EV_NETWORK_UP: gFacts.networkUp = true; gFacts.networkGen++; break;
    case EV_NETWORK_DOWN: gFacts.networkUp = false; break;
    case EV_MQTT_CONNECTED: gFacts.mqttConnected = true; gFacts.mqttGen++; break;
    case EV_MQTT_DISCONNECTED: gFacts.mqttConnected = false; break;
  }
}

// Torn read (io_read_facts reads wifi, then mqtt): when set, the next
// read_facts returns this network pair instead of the live one, with the live
// mqtt pair, as if the network changed between the two getter calls. One call.
static bool gStaleNetworkOnce;
static bool gStaleNetworkUp;
static uint32_t gStaleNetworkGen;

static void fake_read_facts(supervisor_facts_t* out, void*) {
  gReads++;
  *out = gFacts;
  if (gStaleNetworkOnce) {
    gStaleNetworkOnce = false;
    out->networkUp = gStaleNetworkUp;
    out->networkGen = gStaleNetworkGen;
  }
}

static const char* short_name(supervisor_service_id_t id) {
  return id == SUPERVISOR_SVC_MQTT ? "mqtt" : id == SUPERVISOR_SVC_PUBLISHER ? "pub" : "sub";
}

static supervisor_mod_state_t fake_get_state(supervisor_service_id_t id, void*) { return gFake[id].state; }

static sys_status_t fake_call(supervisor_service_id_t id, supervisor_op_t op, void*) {
  fake_svc_t* f = &gFake[id];
  f->calls++;
  sys_status_t st;
  if (op == SUPERVISOR_OP_START) {
    if (f->state == SUPERVISOR_MOD_RUNNING) gViolations++;  // a task is (maybe) still alive
    if (id != SUPERVISOR_SVC_MQTT && gFake[SUPERVISOR_SVC_MQTT].state != SUPERVISOR_MOD_RUNNING) gViolations++;
    if (f->state == SUPERVISOR_MOD_UNINITIALISED) {
      st = SYS_ERR_INVALID_STATE;
    } else {
      st = f->startResult;
    }
    if (st == SYS_OK) {
      f->state = SUPERVISOR_MOD_RUNNING;
      f->starts++;
      // The broker answers while the pass is still running: the mqtt getter
      // changes, the pass keeps using the snapshot it read at its start.
      if (id == SUPERVISOR_SVC_MQTT && gConnectOnMqttStart) ev(EV_MQTT_CONNECTED);
    }
  } else {
    if (f->state == SUPERVISOR_MOD_UNINITIALISED) {
      st = SYS_ERR_INVALID_STATE;
    } else if (f->state == SUPERVISOR_MOD_IDLE) {
      st = SYS_OK;
    } else if (f->stopFailuresLeft > 0) {
      f->stopFailuresLeft--;
      st = SYS_ERR_TIMEOUT;  // module state stays RUNNING
    } else {
      f->state = SUPERVISOR_MOD_IDLE;
      f->stops++;
      st = SYS_OK;
    }
  }
  char item[16];
  snprintf(item, sizeof(item), "%c%s%s ", op == SUPERVISOR_OP_START ? '+' : '-', short_name(id),
           st == SYS_OK ? "" : "!");
  strncat(gCalls, item, sizeof(gCalls) - strlen(gCalls) - 1);
  return st;
}

static void fake_report(const supervisor_report_t* r, void*) {
  gReports[r->kind]++;
  if (r->kind == SUPERVISOR_REPORT_FACTS) gLastReportedFacts = *r->facts;
  if (r->kind == SUPERVISOR_REPORT_FAILED) gLastFailed = *r;
  if (r->kind == SUPERVISOR_REPORT_RECOVERED) gLastRecovered = *r;
  if (r->kind == SUPERVISOR_REPORT_UNAVAILABLE) gLastUnavailable = r->svc;
  if (r->kind == SUPERVISOR_REPORT_ACTION && r->reason == SUPERVISOR_REASON_RETRY_STOP) gRetryStopActions++;
  if (r->kind == SUPERVISOR_REPORT_ACTION && gActionCount < 8) {
    gActions[gActionCount].svc = r->svc;
    gActions[gActionCount].op = r->op;
    gActions[gActionCount].reason = r->reason;
    gActionCount++;
  }
}

static const supervisor_io_t kIo = {fake_read_facts, fake_get_state, fake_call, fake_report, NULL};

static supervisor_t gSup;
static uint32_t gNow;

// One pass, like the adapter's (wake-up or tick); returns the calls made.
static const char* pass(void) {
  gCalls[0] = '\0';
  gActionCount = 0;
  system_supervisor_reconcile(&gSup, gNow, &kIo);
  return gCalls;
}

static void all_ok_services(void) {
  for (int i = 0; i < SUPERVISOR_SVC_COUNT; i++) {
    memset(&gFake[i], 0, sizeof(gFake[i]));
    gFake[i].state = SUPERVISOR_MOD_IDLE;
    gFake[i].startResult = SYS_OK;
  }
}

// Network up, broker connected, everything running.
static void bring_all_up(void) {
  ev(EV_NETWORK_UP);
  TEST_ASSERT_EQUAL_STRING("+mqtt ", pass());
  ev(EV_MQTT_CONNECTED);
  TEST_ASSERT_EQUAL_STRING("+pub +sub ", pass());
}

static bool running(supervisor_service_id_t id) { return gFake[id].state == SUPERVISOR_MOD_RUNNING; }

void setUp(void) {
  system_supervisor_reset(&gSup);
  system_supervisor_facts_reset(&gFacts);
  all_ok_services();
  gCalls[0] = '\0';
  gViolations = 0;
  memset(gReports, 0, sizeof(gReports));
  memset(&gLastFailed, 0, sizeof(gLastFailed));
  memset(&gLastRecovered, 0, sizeof(gLastRecovered));
  gLastUnavailable = SUPERVISOR_SVC_COUNT;
  gRetryStopActions = 0;
  gConnectOnMqttStart = false;
  gActionCount = 0;
  gReads = 0;
  gStaleNetworkOnce = false;
  gStaleNetworkUp = false;
  gStaleNetworkGen = 0;
  memset(&gLastReportedFacts, 0, sizeof(gLastReportedFacts));
  gNow = 1000;
}
void tearDown(void) { TEST_ASSERT_EQUAL_MESSAGE(0, gViolations, "start while alive or without mqtt"); }

// ------------------------------------------------------------ facts

void test_facts_reset_and_equal(void) {
  supervisor_facts_t zero;
  memset(&zero, 0xA5, sizeof(zero));
  system_supervisor_facts_reset(&zero);
  TEST_ASSERT_TRUE(system_supervisor_facts_equal(&zero, &gFacts));
  ev(EV_MQTT_CONNECTED);
  TEST_ASSERT_FALSE(system_supervisor_facts_equal(&zero, &gFacts));
  TEST_ASSERT_TRUE(system_supervisor_facts_equal(NULL, NULL));
  TEST_ASSERT_FALSE(system_supervisor_facts_equal(&zero, NULL));
  system_supervisor_facts_reset(NULL);  // must not crash
}

void test_reconcile_reads_the_facts_once_per_pass(void) {
  pass();
  TEST_ASSERT_EQUAL(1, gReads);
  gConnectOnMqttStart = true;  // the getters change during the pass
  ev(EV_NETWORK_UP);
  TEST_ASSERT_EQUAL_STRING("+mqtt ", pass());
  TEST_ASSERT_EQUAL(2, gReads);
  TEST_ASSERT_EQUAL_STRING("+pub +sub ", pass());
  TEST_ASSERT_EQUAL(3, gReads);
}

void test_reconcile_without_read_facts_does_nothing(void) {
  supervisor_io_t io = kIo;
  io.read_facts = NULL;
  ev(EV_NETWORK_UP);
  TEST_ASSERT_EQUAL(0, system_supervisor_reconcile(&gSup, gNow, &io));
  TEST_ASSERT_EQUAL_STRING("", gCalls);
  TEST_ASSERT_EQUAL(0, gReports[SUPERVISOR_REPORT_FACTS]);
}

// ------------------------------------------------------------ lost events (ISS-040)
// The module's getter changes, but its event never reaches the supervisor
// (event_post gave up on a full default loop queue): no wake-up, so the next
// pass is the periodic tick. That pass must act on the getters alone.

void test_lost_mqtt_connected_next_pass_starts_publisher_and_subscriber(void) {
  ev(EV_NETWORK_UP);
  TEST_ASSERT_EQUAL_STRING("+mqtt ", pass());
  TEST_ASSERT_EQUAL_STRING("", pass());
  // mqtt connects; APP_EVENT_MQTT_CONNECTED is lost.
  gFacts.mqttConnected = true;
  gFacts.mqttGen++;
  gNow += 1000;  // SUPERVISOR_TICK_MS
  TEST_ASSERT_EQUAL_STRING("+pub +sub ", pass());
  // The change is logged although no event arrived: network up, then this.
  TEST_ASSERT_EQUAL(2, gReports[SUPERVISOR_REPORT_FACTS]);
  TEST_ASSERT_TRUE(gLastReportedFacts.mqttConnected);
  TEST_ASSERT_EQUAL_UINT32(1, gLastReportedFacts.mqttGen);
  TEST_ASSERT_EQUAL_STRING("", pass());
}

void test_lost_network_up_next_pass_starts_mqtt(void) {
  bring_all_up();
  ev(EV_NETWORK_DOWN);
  ev(EV_MQTT_DISCONNECTED);
  TEST_ASSERT_EQUAL_STRING("-pub -sub -mqtt ", pass());
  // The station gets an IP again; APP_EVENT_NETWORK_UP is lost.
  gFacts.networkUp = true;
  gFacts.networkGen++;
  gNow += 1000;
  TEST_ASSERT_EQUAL_STRING("+mqtt ", pass());
  TEST_ASSERT_EQUAL_UINT32(2, gSup.svc[SUPERVISOR_SVC_MQTT].startNetworkGen);
  TEST_ASSERT_TRUE(gLastReportedFacts.networkUp);
  TEST_ASSERT_EQUAL_UINT32(2, gLastReportedFacts.networkGen);
}

void test_missed_network_down_up_pair_restarts_mqtt(void) {
  bring_all_up();
  // NETWORK_DOWN and NETWORK_UP both lost: up before and after, count changed.
  gFacts.networkGen++;
  gNow += 1000;
  TEST_ASSERT_EQUAL_STRING("-pub -sub -mqtt +mqtt ", pass());
  TEST_ASSERT_EQUAL(SUPERVISOR_REASON_NETWORK_RECONNECT, gActions[2].reason);
  TEST_ASSERT_EQUAL(SUPERVISOR_REASON_NETWORK_RECONNECT, gActions[3].reason);
  TEST_ASSERT_EQUAL(2, gFake[SUPERVISOR_SVC_MQTT].starts);
}

void test_missed_disconnected_connected_pair_restarts_only_subscriber(void) {
  bring_all_up();
  // MQTT_DISCONNECTED and MQTT_CONNECTED both lost: connected before and
  // after, count changed (new broker session, subscriptions may be gone).
  gFacts.mqttGen++;
  gNow += 1000;
  TEST_ASSERT_EQUAL_STRING("-sub +sub ", pass());
  TEST_ASSERT_EQUAL(SUPERVISOR_REASON_BROKER_RECONNECT, gActions[0].reason);
  TEST_ASSERT_EQUAL(1, gFake[SUPERVISOR_SVC_PUBLISHER].starts);
  TEST_ASSERT_EQUAL(0, gFake[SUPERVISOR_SVC_PUBLISHER].stops);
  TEST_ASSERT_EQUAL(2, gFake[SUPERVISOR_SVC_SUBSCRIBER].starts);
  TEST_ASSERT_EQUAL_STRING("", pass());
}

// ------------------------------------------------------------ torn snapshot
// io_read_facts reads wifi_get_link(), then mqtt_get_link(): a change between
// the two calls gives a network pair one step older than the mqtt pair.

void test_torn_snapshot_old_network_new_mqtt_converges_next_pass(void) {
  bring_all_up();  // networkGen 1, mqttGen 1
  ev(EV_MQTT_DISCONNECTED);
  TEST_ASSERT_EQUAL_STRING("-pub -sub ", pass());
  // The network goes down and up (gen 2) and mqtt connects again (gen 2), but
  // this pass read the network pair before the flap: up, gen 1.
  ev(EV_NETWORK_DOWN);
  ev(EV_NETWORK_UP);
  ev(EV_MQTT_CONNECTED);
  gStaleNetworkOnce = true;
  gStaleNetworkUp = true;
  gStaleNetworkGen = 1;
  gNow += 1000;
  // Looks like a broker reconnect of the running mqtt: pub/sub may start.
  TEST_ASSERT_EQUAL_STRING("+pub +sub ", pass());
  TEST_ASSERT_EQUAL_UINT32(1, gLastReportedFacts.networkGen);
  // The next pass sees network gen 2 and restarts mqtt (and pub/sub with it).
  gNow += 1000;
  TEST_ASSERT_EQUAL_STRING("-pub -sub -mqtt +mqtt ", pass());
  TEST_ASSERT_EQUAL(SUPERVISOR_REASON_NETWORK_RECONNECT, gActions[2].reason);
  TEST_ASSERT_EQUAL(SUPERVISOR_REASON_NETWORK_RECONNECT, gActions[3].reason);
  TEST_ASSERT_EQUAL_UINT32(2, gSup.svc[SUPERVISOR_SVC_MQTT].startNetworkGen);
  // The old mqtt task's cleanup cleared the link; the new task connects.
  ev(EV_MQTT_DISCONNECTED);
  ev(EV_MQTT_CONNECTED);  // mqttGen 3
  gNow += 1000;
  TEST_ASSERT_EQUAL_STRING("+pub +sub ", pass());
  TEST_ASSERT_EQUAL_STRING("", pass());
  TEST_ASSERT_TRUE(running(SUPERVISOR_SVC_MQTT));
  TEST_ASSERT_TRUE(running(SUPERVISOR_SVC_PUBLISHER));
  TEST_ASSERT_TRUE(running(SUPERVISOR_SVC_SUBSCRIBER));
  TEST_ASSERT_EQUAL(2, gFake[SUPERVISOR_SVC_MQTT].starts);
  TEST_ASSERT_EQUAL_UINT32(3, gSup.svc[SUPERVISOR_SVC_SUBSCRIBER].startMqttGen);
  TEST_ASSERT_EQUAL_UINT32(3, gSup.svc[SUPERVISOR_SVC_PUBLISHER].startMqttGen);
}

// ------------------------------------------------------------ sync

void test_sync_maps_module_states(void) {
  system_supervisor_sync(&gSup, SUPERVISOR_SVC_MQTT, SUPERVISOR_MOD_UNINITIALISED);
  TEST_ASSERT_EQUAL(SUPERVISOR_STATUS_UNAVAILABLE, gSup.svc[SUPERVISOR_SVC_MQTT].status);
  system_supervisor_sync(&gSup, SUPERVISOR_SVC_PUBLISHER, SUPERVISOR_MOD_RUNNING);
  TEST_ASSERT_EQUAL(SUPERVISOR_STATUS_RUNNING, gSup.svc[SUPERVISOR_SVC_PUBLISHER].status);
  system_supervisor_sync(&gSup, SUPERVISOR_SVC_PUBLISHER, SUPERVISOR_MOD_IDLE);
  TEST_ASSERT_EQUAL(SUPERVISOR_STATUS_STOPPED, gSup.svc[SUPERVISOR_SVC_PUBLISHER].status);
}

void test_sync_running_module_keeps_stop_pending(void) {
  gSup.svc[SUPERVISOR_SVC_SUBSCRIBER].status = SUPERVISOR_STATUS_STOP_PENDING;
  system_supervisor_sync(&gSup, SUPERVISOR_SVC_SUBSCRIBER, SUPERVISOR_MOD_RUNNING);
  TEST_ASSERT_EQUAL(SUPERVISOR_STATUS_STOP_PENDING, gSup.svc[SUPERVISOR_SVC_SUBSCRIBER].status);
  system_supervisor_sync(&gSup, SUPERVISOR_SVC_SUBSCRIBER, SUPERVISOR_MOD_IDLE);
  TEST_ASSERT_EQUAL(SUPERVISOR_STATUS_STOPPED, gSup.svc[SUPERVISOR_SVC_SUBSCRIBER].status);
}

void test_sync_ignores_bad_arguments(void) {
  system_supervisor_sync(NULL, SUPERVISOR_SVC_MQTT, SUPERVISOR_MOD_RUNNING);
  system_supervisor_sync(&gSup, SUPERVISOR_SVC_COUNT, SUPERVISOR_MOD_RUNNING);
  for (int i = 0; i < SUPERVISOR_SVC_COUNT; i++) TEST_ASSERT_EQUAL(SUPERVISOR_STATUS_STOPPED, gSup.svc[i].status);
}

// ------------------------------------------------------------ plan basics

void test_plan_null_arguments_give_empty_plan(void) {
  supervisor_plan_t p;
  p.count = 7;
  system_supervisor_plan(NULL, &gFacts, 0, &p);
  TEST_ASSERT_EQUAL(0, p.count);
  p.count = 7;
  system_supervisor_plan(&gSup, NULL, 0, &p);
  TEST_ASSERT_EQUAL(0, p.count);
  system_supervisor_plan(&gSup, &gFacts, 0, NULL);  // must not crash
  TEST_ASSERT_EQUAL(0, system_supervisor_reconcile(&gSup, 0, NULL));
  TEST_ASSERT_EQUAL(0, system_supervisor_reconcile(NULL, 0, &kIo));
}

void test_boot_without_network_does_nothing(void) {
  TEST_ASSERT_EQUAL_STRING("", pass());
  TEST_ASSERT_EQUAL_STRING("", pass());
  TEST_ASSERT_EQUAL(1, gReports[SUPERVISOR_REPORT_FACTS]);  // first pass reports the facts once
}

void test_network_up_starts_only_mqtt(void) {
  ev(EV_NETWORK_UP);
  TEST_ASSERT_EQUAL_STRING("+mqtt ", pass());
  TEST_ASSERT_EQUAL_STRING("", pass());  // steady state: nothing
}

void test_connected_starts_publisher_then_subscriber(void) {
  bring_all_up();
  TEST_ASSERT_EQUAL_STRING("", pass());
  TEST_ASSERT_EQUAL_UINT32(1, gSup.svc[SUPERVISOR_SVC_SUBSCRIBER].startMqttGen);
}

void test_up_and_connected_in_one_pass_waits_for_a_connect_of_the_new_mqtt(void) {
  // Facts say connected, but mqtt was not running: a snapshot older than the
  // start (defensive; the getter is cleared when an mqtt task ends). Only a
  // connect counted after the start counts.
  ev(EV_NETWORK_UP);
  ev(EV_MQTT_CONNECTED);
  TEST_ASSERT_EQUAL_STRING("+mqtt ", pass());
  TEST_ASSERT_EQUAL_STRING("", pass());
  ev(EV_MQTT_CONNECTED);
  TEST_ASSERT_EQUAL_STRING("+pub +sub ", pass());
}

void test_connected_during_the_mqtt_start_pass_is_used_by_the_next_pass(void) {
  gConnectOnMqttStart = true;
  ev(EV_NETWORK_UP);
  TEST_ASSERT_EQUAL_STRING("+mqtt ", pass());  // snapshot had no connection yet
  TEST_ASSERT_TRUE(gFacts.mqttConnected);      // live facts already have it
  TEST_ASSERT_EQUAL_UINT32(0, gSup.svc[SUPERVISOR_SVC_MQTT].startMqttGen);
  TEST_ASSERT_EQUAL_STRING("+pub +sub ", pass());
  TEST_ASSERT_EQUAL_STRING("", pass());
}

// Defensive: with the getters the mqtt link is cleared by the old task's
// cleanup before mqtt_stop() returns, so a connection counted after the restart
// belongs to the new task. These tests feed a link that does not follow that
// (a connect counted after the start that the planner cannot tell from a real
// one, then a drop and a new connect) and check that the services still
// converge without a start while alive.
void test_stale_connected_after_mqtt_restart_converges(void) {
  bring_all_up();  // mqttGen 1
  // Network flap collapsed into one pass: mqtt restarted with snapshot mqttGen 1.
  ev(EV_NETWORK_DOWN);
  ev(EV_NETWORK_UP);
  TEST_ASSERT_EQUAL_STRING("-pub -sub -mqtt +mqtt ", pass());
  // A connect counted after the start that is not a session of the new task:
  // it cannot be told from a real one, so pub/sub start early.
  ev(EV_MQTT_CONNECTED);  // mqttGen 2 (not a real session)
  TEST_ASSERT_EQUAL_STRING("+pub +sub ", pass());
  // Then a drop and the new task's real connect between two passes: the
  // subscriber renews its subscriptions on the new session.
  ev(EV_MQTT_DISCONNECTED);
  ev(EV_MQTT_CONNECTED);  // mqttGen 3 (real)
  TEST_ASSERT_EQUAL_STRING("-sub +sub ", pass());
  TEST_ASSERT_EQUAL_STRING("", pass());
  TEST_ASSERT_TRUE(running(SUPERVISOR_SVC_MQTT));
  TEST_ASSERT_TRUE(running(SUPERVISOR_SVC_PUBLISHER));
  TEST_ASSERT_TRUE(running(SUPERVISOR_SVC_SUBSCRIBER));
  TEST_ASSERT_EQUAL_UINT32(3, gSup.svc[SUPERVISOR_SVC_SUBSCRIBER].startMqttGen);
}

void test_stale_connected_after_mqtt_restart_not_collapsed_converges(void) {
  bring_all_up();
  ev(EV_NETWORK_DOWN);
  ev(EV_NETWORK_UP);
  TEST_ASSERT_EQUAL_STRING("-pub -sub -mqtt +mqtt ", pass());
  ev(EV_MQTT_CONNECTED);  // not a real session (defensive, see above)
  TEST_ASSERT_EQUAL_STRING("+pub +sub ", pass());
  ev(EV_MQTT_DISCONNECTED);  // seen by a pass of its own
  TEST_ASSERT_EQUAL_STRING("-pub -sub ", pass());
  ev(EV_MQTT_CONNECTED);  // real
  TEST_ASSERT_EQUAL_STRING("+pub +sub ", pass());
  TEST_ASSERT_EQUAL_STRING("", pass());
}

void test_disconnected_stops_publisher_and_subscriber_keeps_mqtt(void) {
  bring_all_up();
  ev(EV_MQTT_DISCONNECTED);
  TEST_ASSERT_EQUAL_STRING("-pub -sub ", pass());
  TEST_ASSERT_TRUE(running(SUPERVISOR_SVC_MQTT));
  ev(EV_MQTT_CONNECTED);  // auto-reconnect of the same mqtt task
  TEST_ASSERT_EQUAL_STRING("+pub +sub ", pass());
}

void test_network_down_stops_in_order_publisher_subscriber_mqtt(void) {
  bring_all_up();
  ev(EV_NETWORK_DOWN);
  // The snapshot still reads the broker connected (mqtt has not noticed the
  // loss; its cleanup clears the link during this pass's stop): still stops all.
  TEST_ASSERT_EQUAL_STRING("-pub -sub -mqtt ", pass());
  ev(EV_MQTT_DISCONNECTED);  // the cleanup (the fake stop does not clear the link)
  TEST_ASSERT_EQUAL_STRING("", pass());
}

void test_duplicate_network_down_is_harmless(void) {
  bring_all_up();
  ev(EV_NETWORK_DOWN);
  TEST_ASSERT_EQUAL_STRING("-pub -sub -mqtt ", pass());
  ev(EV_MQTT_DISCONNECTED);
  ev(EV_NETWORK_DOWN);
  TEST_ASSERT_EQUAL_STRING("", pass());
  ev(EV_NETWORK_DOWN);
  TEST_ASSERT_EQUAL_STRING("", pass());
}

// ------------------------------------------------------------ collapsed flaps

void test_fast_network_down_up_restarts_mqtt(void) {
  bring_all_up();
  ev(EV_NETWORK_DOWN);
  ev(EV_NETWORK_UP);  // both before the next pass
  TEST_ASSERT_EQUAL_STRING("-pub -sub -mqtt +mqtt ", pass());
  // Defensive: the fake mqtt stop does not clear the link (the real cleanup
  // does, before mqtt_stop() returns), so the next snapshots are older than
  // the start: connected with the old generation. Pub/sub wait for a connect
  // counted after the start.
  TEST_ASSERT_EQUAL_STRING("", pass());
  ev(EV_MQTT_DISCONNECTED);
  TEST_ASSERT_EQUAL_STRING("", pass());
  ev(EV_MQTT_CONNECTED);
  TEST_ASSERT_EQUAL_STRING("+pub +sub ", pass());
}

void test_fast_network_flap_with_stale_connected_does_not_start_pub_sub(void) {
  bring_all_up();
  ev(EV_NETWORK_DOWN);
  ev(EV_NETWORK_UP);
  TEST_ASSERT_EQUAL_STRING("-pub -sub -mqtt +mqtt ", pass());
  // Defensive: a link older than the start (the real cleanup clears it before
  // mqtt_stop() returns; the fake stop does not).
  TEST_ASSERT_TRUE(gFacts.mqttConnected);
  TEST_ASSERT_EQUAL_STRING("", pass());
  TEST_ASSERT_FALSE(running(SUPERVISOR_SVC_PUBLISHER));
  TEST_ASSERT_FALSE(running(SUPERVISOR_SVC_SUBSCRIBER));
}

void test_fast_broker_reconnect_restarts_only_subscriber(void) {
  bring_all_up();
  ev(EV_MQTT_DISCONNECTED);
  ev(EV_MQTT_CONNECTED);  // collapsed into "still connected", new generation
  TEST_ASSERT_EQUAL_STRING("-sub +sub ", pass());
  TEST_ASSERT_EQUAL(1, gFake[SUPERVISOR_SVC_PUBLISHER].starts);
  TEST_ASSERT_EQUAL(2, gFake[SUPERVISOR_SVC_SUBSCRIBER].starts);
  TEST_ASSERT_EQUAL_STRING("", pass());
}

void test_subscriber_restart_reason_is_broker_reconnect(void) {
  bring_all_up();
  ev(EV_MQTT_CONNECTED);
  supervisor_plan_t p;
  system_supervisor_sync(&gSup, SUPERVISOR_SVC_MQTT, SUPERVISOR_MOD_RUNNING);
  system_supervisor_plan(&gSup, &gFacts, gNow, &p);
  TEST_ASSERT_EQUAL(2, p.count);
  TEST_ASSERT_EQUAL(SUPERVISOR_SVC_SUBSCRIBER, p.actions[0].svc);
  TEST_ASSERT_EQUAL(SUPERVISOR_OP_STOP, p.actions[0].op);
  TEST_ASSERT_EQUAL(SUPERVISOR_REASON_BROKER_RECONNECT, p.actions[0].reason);
  TEST_ASSERT_EQUAL(SUPERVISOR_OP_START, p.actions[1].op);
  TEST_ASSERT_EQUAL(SUPERVISOR_REASON_BROKER_RECONNECT, p.actions[1].reason);
}

void test_ten_fast_broker_flaps_end_with_one_of_each_running(void) {
  bring_all_up();
  for (int i = 0; i < 10; i++) {
    ev(EV_MQTT_DISCONNECTED);
    if (i % 2) pass();  // sometimes the supervisor sees the gap, sometimes not
    ev(EV_MQTT_CONNECTED);
    pass();
  }
  TEST_ASSERT_TRUE(running(SUPERVISOR_SVC_MQTT));
  TEST_ASSERT_TRUE(running(SUPERVISOR_SVC_PUBLISHER));
  TEST_ASSERT_TRUE(running(SUPERVISOR_SVC_SUBSCRIBER));
  TEST_ASSERT_EQUAL(1, gFake[SUPERVISOR_SVC_MQTT].starts);
  TEST_ASSERT_EQUAL(11, gFake[SUPERVISOR_SVC_SUBSCRIBER].starts);  // renewed after every connect
  TEST_ASSERT_EQUAL(gSup.svc[SUPERVISOR_SVC_SUBSCRIBER].startMqttGen, gFacts.mqttGen);
  TEST_ASSERT_EQUAL_STRING("", pass());
}

void test_ten_fast_network_flaps_end_converged(void) {
  bring_all_up();
  for (int i = 0; i < 10; i++) {
    ev(EV_NETWORK_DOWN);
    if (i % 3 == 0) pass();
    ev(EV_MQTT_DISCONNECTED);  // mqtt cleanup or onDisconnect
    ev(EV_NETWORK_UP);
    pass();
    ev(EV_MQTT_CONNECTED);
    pass();
  }
  TEST_ASSERT_TRUE(running(SUPERVISOR_SVC_MQTT));
  TEST_ASSERT_TRUE(running(SUPERVISOR_SVC_PUBLISHER));
  TEST_ASSERT_TRUE(running(SUPERVISOR_SVC_SUBSCRIBER));
  TEST_ASSERT_EQUAL(11, gFake[SUPERVISOR_SVC_MQTT].starts);
  TEST_ASSERT_EQUAL(gSup.svc[SUPERVISOR_SVC_MQTT].startNetworkGen, gFacts.networkGen);
  TEST_ASSERT_EQUAL_STRING("", pass());
}

// ------------------------------------------------------------ stop timeouts

void test_mqtt_stop_timeout_is_retried_next_pass(void) {
  bring_all_up();
  gFake[SUPERVISOR_SVC_MQTT].stopFailuresLeft = 1;
  ev(EV_NETWORK_DOWN);
  TEST_ASSERT_EQUAL_STRING("-pub -sub -mqtt! ", pass());
  TEST_ASSERT_EQUAL(SUPERVISOR_STATUS_STOP_PENDING, gSup.svc[SUPERVISOR_SVC_MQTT].status);
  TEST_ASSERT_EQUAL(1, gReports[SUPERVISOR_REPORT_FAILED]);
  TEST_ASSERT_EQUAL(SYS_ERR_TIMEOUT, gLastFailed.status);
  TEST_ASSERT_EQUAL_UINT32(1, gLastFailed.failures);
  TEST_ASSERT_FALSE(gLastFailed.persistent);

  TEST_ASSERT_EQUAL_STRING("-mqtt ", pass());
  TEST_ASSERT_EQUAL(SUPERVISOR_STATUS_STOPPED, gSup.svc[SUPERVISOR_SVC_MQTT].status);
  TEST_ASSERT_EQUAL(1, gReports[SUPERVISOR_REPORT_RECOVERED]);
  TEST_ASSERT_EQUAL_UINT32(1, gLastRecovered.failures);
  TEST_ASSERT_EQUAL_STRING("", pass());
}

void test_pending_mqtt_stop_never_followed_by_start_until_it_succeeds(void) {
  bring_all_up();
  gFake[SUPERVISOR_SVC_MQTT].stopFailuresLeft = 2;
  ev(EV_NETWORK_DOWN);
  TEST_ASSERT_EQUAL_STRING("-pub -sub -mqtt! ", pass());
  ev(EV_MQTT_DISCONNECTED);
  ev(EV_NETWORK_UP);  // network back while the stop is pending
  TEST_ASSERT_EQUAL_STRING("-mqtt! ", pass());  // start skipped: stop failed again
  TEST_ASSERT_EQUAL_STRING("-mqtt +mqtt ", pass());
  TEST_ASSERT_EQUAL(SUPERVISOR_STATUS_RUNNING, gSup.svc[SUPERVISOR_SVC_MQTT].status);
  ev(EV_MQTT_CONNECTED);
  TEST_ASSERT_EQUAL_STRING("+pub +sub ", pass());
}

void test_pending_stop_retry_reason_then_start(void) {
  gSup.svc[SUPERVISOR_SVC_MQTT].status = SUPERVISOR_STATUS_STOP_PENDING;
  ev(EV_NETWORK_UP);
  supervisor_plan_t p;
  system_supervisor_plan(&gSup, &gFacts, gNow, &p);
  TEST_ASSERT_EQUAL(2, p.count);
  TEST_ASSERT_EQUAL(SUPERVISOR_OP_STOP, p.actions[0].op);
  TEST_ASSERT_EQUAL(SUPERVISOR_REASON_RETRY_STOP, p.actions[0].reason);
  TEST_ASSERT_EQUAL(SUPERVISOR_OP_START, p.actions[1].op);
  TEST_ASSERT_EQUAL(SUPERVISOR_SVC_MQTT, p.actions[1].svc);
}

void test_subscriber_stop_timeout_does_not_block_mqtt_stop(void) {
  bring_all_up();
  gFake[SUPERVISOR_SVC_SUBSCRIBER].stopFailuresLeft = 1;
  ev(EV_NETWORK_DOWN);
  TEST_ASSERT_EQUAL_STRING("-pub -sub! -mqtt ", pass());
  TEST_ASSERT_EQUAL_STRING("-sub ", pass());
  TEST_ASSERT_FALSE(running(SUPERVISOR_SVC_SUBSCRIBER));
}

void test_pending_subscriber_stop_while_connected_restarts_after_retry(void) {
  bring_all_up();
  gFake[SUPERVISOR_SVC_SUBSCRIBER].stopFailuresLeft = 1;
  ev(EV_MQTT_CONNECTED);  // collapsed reconnect -> restart
  TEST_ASSERT_EQUAL_STRING("-sub! ", pass());  // start skipped
  TEST_ASSERT_EQUAL_STRING("-sub +sub ", pass());
}

void test_stop_failures_escalate_and_thin_out(void) {
  bring_all_up();
  gFake[SUPERVISOR_SVC_MQTT].stopFailuresLeft = 1000;
  ev(EV_NETWORK_DOWN);
  int reportsAt[40];
  int n = 0;
  for (int i = 1; i <= 33; i++) {
    int before = gReports[SUPERVISOR_REPORT_FAILED];
    pass();
    if (gReports[SUPERVISOR_REPORT_FAILED] != before) reportsAt[n++] = i;
  }
  int expected[] = {1, 2, 3, 4, 5, 8, 16, 32};
  TEST_ASSERT_EQUAL(8, n);
  TEST_ASSERT_EQUAL_INT_ARRAY(expected, reportsAt, 8);
  TEST_ASSERT_TRUE(gLastFailed.persistent);
  TEST_ASSERT_EQUAL_UINT32(32, gLastFailed.failures);
  TEST_ASSERT_EQUAL(SUPERVISOR_STATUS_STOP_PENDING, gSup.svc[SUPERVISOR_SVC_MQTT].status);
  // Retry announcements thin out on the same schedule: attempts 2-5, 8, 16, 32
  // (pass 1 is the first, NOT_WANTED stop).
  TEST_ASSERT_EQUAL(7, gRetryStopActions);
}

void test_retry_stop_announced_before_each_reported_attempt(void) {
  bring_all_up();
  gFake[SUPERVISOR_SVC_MQTT].stopFailuresLeft = 6;
  ev(EV_NETWORK_DOWN);
  pass();                                 // attempt 1 (not a retry)
  for (int i = 2; i <= 5; i++) pass();    // attempts 2-5: announced
  TEST_ASSERT_EQUAL(4, gRetryStopActions);
  pass();                                 // attempt 6: silent, fails
  TEST_ASSERT_EQUAL(4, gRetryStopActions);
  TEST_ASSERT_EQUAL_STRING("-mqtt ", pass());  // attempt 7: silent, succeeds
  TEST_ASSERT_EQUAL(4, gRetryStopActions);
  TEST_ASSERT_EQUAL(1, gReports[SUPERVISOR_REPORT_RECOVERED]);  // success always reported
  TEST_ASSERT_EQUAL_UINT32(6, gLastRecovered.failures);
}

void test_failure_report_schedule(void) {
  TEST_ASSERT_FALSE(system_supervisor_should_report_failure(0));
  for (uint32_t i = 1; i <= SUPERVISOR_PERSISTENT_FAILURES; i++) {
    TEST_ASSERT_TRUE(system_supervisor_should_report_failure(i));
  }
  TEST_ASSERT_FALSE(system_supervisor_should_report_failure(6));
  TEST_ASSERT_FALSE(system_supervisor_should_report_failure(7));
  TEST_ASSERT_TRUE(system_supervisor_should_report_failure(8));
  TEST_ASSERT_FALSE(system_supervisor_should_report_failure(9));
  TEST_ASSERT_TRUE(system_supervisor_should_report_failure(1024));
  TEST_ASSERT_TRUE(system_supervisor_should_report_failure(0x80000000u));
  TEST_ASSERT_FALSE(system_supervisor_should_report_failure(UINT32_MAX));
}

// ------------------------------------------------------------ start failures

void test_backoff_values(void) {
  TEST_ASSERT_EQUAL_UINT32(0, system_supervisor_backoff_ms(0));
  TEST_ASSERT_EQUAL_UINT32(1000, system_supervisor_backoff_ms(1));
  TEST_ASSERT_EQUAL_UINT32(2000, system_supervisor_backoff_ms(2));
  TEST_ASSERT_EQUAL_UINT32(16000, system_supervisor_backoff_ms(5));
  TEST_ASSERT_EQUAL_UINT32(30000, system_supervisor_backoff_ms(6));
  TEST_ASSERT_EQUAL_UINT32(30000, system_supervisor_backoff_ms(UINT32_MAX));
}

void test_start_failure_backs_off_instead_of_spinning(void) {
  gFake[SUPERVISOR_SVC_MQTT].startResult = SYS_ERR_NO_MEMORY;
  ev(EV_NETWORK_UP);
  TEST_ASSERT_EQUAL_STRING("+mqtt! ", pass());
  gNow += 500;
  TEST_ASSERT_EQUAL_STRING("", pass());  // within 1 s backoff
  supervisor_plan_t p;
  system_supervisor_plan(&gSup, &gFacts, gNow, &p);
  TEST_ASSERT_EQUAL(SUPERVISOR_SVC_BIT(SUPERVISOR_SVC_MQTT), p.backoffMask);
  gNow += 500;
  TEST_ASSERT_EQUAL_STRING("+mqtt! ", pass());  // second failure: 2 s
  gNow += 1999;
  TEST_ASSERT_EQUAL_STRING("", pass());
  gFake[SUPERVISOR_SVC_MQTT].startResult = SYS_OK;
  gNow += 1;
  TEST_ASSERT_EQUAL_STRING("+mqtt ", pass());
  TEST_ASSERT_EQUAL(1, gReports[SUPERVISOR_REPORT_RECOVERED]);
  TEST_ASSERT_FALSE(gSup.svc[SUPERVISOR_SVC_MQTT].backoff);
}

void test_backoff_survives_millis_wrap(void) {
  gNow = 0xFFFFFE00u;
  gFake[SUPERVISOR_SVC_MQTT].startResult = SYS_ERR_FAIL;
  ev(EV_NETWORK_UP);
  TEST_ASSERT_EQUAL_STRING("+mqtt! ", pass());
  gNow += 600;  // wrapped, still inside the 1 s backoff
  TEST_ASSERT_EQUAL_STRING("", pass());
  gNow += 400;
  TEST_ASSERT_EQUAL_STRING("+mqtt! ", pass());
}

void test_backoff_dropped_while_not_wanted_so_a_long_idle_cannot_hold_a_start(void) {
  gFake[SUPERVISOR_SVC_MQTT].startResult = SYS_ERR_NO_MEMORY;
  ev(EV_NETWORK_UP);
  TEST_ASSERT_EQUAL_STRING("+mqtt! ", pass());
  TEST_ASSERT_TRUE(gSup.svc[SUPERVISOR_SVC_MQTT].backoff);
  ev(EV_NETWORK_DOWN);
  gNow += 100;  // still inside the 1 s backoff, but mqtt is no longer wanted
  TEST_ASSERT_EQUAL_STRING("", pass());
  TEST_ASSERT_FALSE(gSup.svc[SUPERVISOR_SVC_MQTT].backoff);
  // Network away for more than 2^31 ms: a stale retryAtMs would look like the future.
  gNow += 0x90000000u;
  gFake[SUPERVISOR_SVC_MQTT].startResult = SYS_OK;
  ev(EV_NETWORK_UP);
  TEST_ASSERT_EQUAL_STRING("+mqtt ", pass());
}

void test_expire_backoff_rules(void) {
  ev(EV_NETWORK_UP);  // mqtt wanted
  supervisor_service_t* m = &gSup.svc[SUPERVISOR_SVC_MQTT];
  m->backoff = true;
  m->retryAtMs = 5000;
  system_supervisor_expire_backoff(&gSup, &gFacts, 4999);
  TEST_ASSERT_TRUE(m->backoff);  // wanted and not over yet
  system_supervisor_expire_backoff(&gSup, &gFacts, 5000);
  TEST_ASSERT_FALSE(m->backoff);  // over
  m->backoff = true;
  ev(EV_NETWORK_DOWN);
  system_supervisor_expire_backoff(&gSup, &gFacts, 0);
  TEST_ASSERT_FALSE(m->backoff);  // not wanted
  system_supervisor_expire_backoff(NULL, &gFacts, 0);  // must not crash
  system_supervisor_expire_backoff(&gSup, NULL, 0);
}

void test_publisher_start_failure_does_not_block_subscriber(void) {
  gFake[SUPERVISOR_SVC_PUBLISHER].startResult = SYS_ERR_NO_MEMORY;
  ev(EV_NETWORK_UP);
  pass();
  ev(EV_MQTT_CONNECTED);
  TEST_ASSERT_EQUAL_STRING("+pub! +sub ", pass());
  gNow += 1000;
  gFake[SUPERVISOR_SVC_PUBLISHER].startResult = SYS_OK;
  TEST_ASSERT_EQUAL_STRING("+pub ", pass());
}

// ------------------------------------------------------------ init failed at boot

void test_uninitialised_mqtt_is_never_called_and_reported_once(void) {
  gFake[SUPERVISOR_SVC_MQTT].state = SUPERVISOR_MOD_UNINITIALISED;
  ev(EV_NETWORK_UP);
  for (int i = 0; i < 5; i++) {
    gNow += 1000;
    TEST_ASSERT_EQUAL_STRING("", pass());
  }
  TEST_ASSERT_EQUAL(0, gFake[SUPERVISOR_SVC_MQTT].calls);
  TEST_ASSERT_EQUAL(1, gReports[SUPERVISOR_REPORT_UNAVAILABLE]);
  TEST_ASSERT_EQUAL(SUPERVISOR_SVC_MQTT, gLastUnavailable);
  ev(EV_NETWORK_DOWN);
  ev(EV_NETWORK_UP);
  TEST_ASSERT_EQUAL_STRING("", pass());
  TEST_ASSERT_EQUAL(1, gReports[SUPERVISOR_REPORT_UNAVAILABLE]);
}

void test_unavailable_not_reported_while_not_wanted(void) {
  gFake[SUPERVISOR_SVC_MQTT].state = SUPERVISOR_MOD_UNINITIALISED;
  TEST_ASSERT_EQUAL_STRING("", pass());
  TEST_ASSERT_EQUAL(0, gReports[SUPERVISOR_REPORT_UNAVAILABLE]);
}

void test_uninitialised_publisher_subscriber_still_runs(void) {
  gFake[SUPERVISOR_SVC_PUBLISHER].state = SUPERVISOR_MOD_UNINITIALISED;
  ev(EV_NETWORK_UP);
  TEST_ASSERT_EQUAL_STRING("+mqtt ", pass());
  ev(EV_MQTT_CONNECTED);
  TEST_ASSERT_EQUAL_STRING("+sub ", pass());
  TEST_ASSERT_EQUAL_STRING("", pass());
  TEST_ASSERT_EQUAL(1, gReports[SUPERVISOR_REPORT_UNAVAILABLE]);
  TEST_ASSERT_EQUAL(SUPERVISOR_SVC_PUBLISHER, gLastUnavailable);
  ev(EV_NETWORK_DOWN);
  TEST_ASSERT_EQUAL_STRING("-sub -mqtt ", pass());
  TEST_ASSERT_EQUAL(0, gFake[SUPERVISOR_SVC_PUBLISHER].calls);
}

// ------------------------------------------------------------ skip / apply

void test_skip_rules(void) {
  supervisor_action_t startPub = {SUPERVISOR_SVC_PUBLISHER, SUPERVISOR_OP_START, SUPERVISOR_REASON_WANTED};
  supervisor_action_t stopPub = {SUPERVISOR_SVC_PUBLISHER, SUPERVISOR_OP_STOP, SUPERVISOR_REASON_NOT_WANTED};
  supervisor_action_t startMqtt = {SUPERVISOR_SVC_MQTT, SUPERVISOR_OP_START, SUPERVISOR_REASON_WANTED};
  supervisor_action_t stopMqtt = {SUPERVISOR_SVC_MQTT, SUPERVISOR_OP_STOP, SUPERVISOR_REASON_NOT_WANTED};
  uint8_t mqttFailed = SUPERVISOR_SVC_BIT(SUPERVISOR_SVC_MQTT);
  uint8_t subFailed = SUPERVISOR_SVC_BIT(SUPERVISOR_SVC_SUBSCRIBER);

  TEST_ASSERT_FALSE(system_supervisor_skip(&startPub, 0));
  TEST_ASSERT_TRUE(system_supervisor_skip(&startPub, mqttFailed));   // needs mqtt
  TEST_ASSERT_FALSE(system_supervisor_skip(&stopPub, mqttFailed));   // stopping is always fine
  TEST_ASSERT_TRUE(system_supervisor_skip(&startMqtt, mqttFailed));  // own failure
  TEST_ASSERT_FALSE(system_supervisor_skip(&stopMqtt, subFailed));
  TEST_ASSERT_FALSE(system_supervisor_skip(&startPub, subFailed));
  TEST_ASSERT_TRUE(system_supervisor_skip(NULL, 0));
}

void test_apply_start_records_generations(void) {
  gFacts.networkGen = 7;
  gFacts.mqttGen = 3;
  supervisor_action_t a = {SUPERVISOR_SVC_MQTT, SUPERVISOR_OP_START, SUPERVISOR_REASON_WANTED};
  system_supervisor_apply(&gSup, &a, SYS_OK, &gFacts, 0);
  TEST_ASSERT_EQUAL(SUPERVISOR_STATUS_RUNNING, gSup.svc[SUPERVISOR_SVC_MQTT].status);
  TEST_ASSERT_EQUAL_UINT32(7, gSup.svc[SUPERVISOR_SVC_MQTT].startNetworkGen);
  TEST_ASSERT_EQUAL_UINT32(3, gSup.svc[SUPERVISOR_SVC_MQTT].startMqttGen);
}

// ------------------------------------------------------------ broker unreachable (ISS-043)

// Passes every second (the supervisor tick) until gNow == untilMs, each one
// expected to do nothing. Wrap-safe: untilMs may be past the millis wrap.
static void quiet_until(uint32_t untilMs) {
  while (gNow != untilMs) {
    uint32_t left = untilMs - gNow;
    gNow += left < 1000u ? left : 1000u;
    TEST_ASSERT_EQUAL_STRING("", pass());
  }
}

// Auto-reconnect on, network up, mqtt started, no broker connection. Returns
// the time of the pass after the start, where the broker wait begins.
static uint32_t mqtt_up_without_broker(void) {
  system_supervisor_set_mqtt_auto_reconnect(&gSup, true);
  ev(EV_NETWORK_UP);
  TEST_ASSERT_EQUAL_STRING("+mqtt ", pass());
  gNow += 1000;
  TEST_ASSERT_EQUAL_STRING("", pass());
  TEST_ASSERT_TRUE(gSup.svc[SUPERVISOR_SVC_MQTT].brokerDown);
  TEST_ASSERT_EQUAL_UINT32(gNow, gSup.svc[SUPERVISOR_SVC_MQTT].brokerDownSinceMs);
  return gNow;
}

static void assert_actions(supervisor_reason_t stopReason, supervisor_reason_t startReason) {
  TEST_ASSERT_EQUAL(2, gActionCount);
  TEST_ASSERT_EQUAL(SUPERVISOR_SVC_MQTT, gActions[0].svc);
  TEST_ASSERT_EQUAL(SUPERVISOR_OP_STOP, gActions[0].op);
  TEST_ASSERT_EQUAL(stopReason, gActions[0].reason);
  TEST_ASSERT_EQUAL(SUPERVISOR_SVC_MQTT, gActions[1].svc);
  TEST_ASSERT_EQUAL(SUPERVISOR_OP_START, gActions[1].op);
  TEST_ASSERT_EQUAL(startReason, gActions[1].reason);
}

static void assert_broker_restart(void) {
  TEST_ASSERT_EQUAL_STRING("-mqtt +mqtt ", pass());
  assert_actions(SUPERVISOR_REASON_BROKER_UNREACHABLE, SUPERVISOR_REASON_BROKER_UNREACHABLE);
  TEST_ASSERT_FALSE(gSup.svc[SUPERVISOR_SVC_MQTT].brokerDown);  // wait starts over
}

void test_broker_unreachable_restarts_mqtt_after_5_minutes_and_again_5_minutes_later(void) {
  uint32_t t0 = mqtt_up_without_broker();
  quiet_until(t0 + SUPERVISOR_BROKER_RESTART_MS - 1u);  // 4:59.999: nothing
  gNow = t0 + SUPERVISOR_BROKER_RESTART_MS;              // 5:00
  assert_broker_restart();
  TEST_ASSERT_TRUE(running(SUPERVISOR_SVC_MQTT));

  // Still no broker: the wait restarts from the first pass after the new start.
  gNow += 1000;
  TEST_ASSERT_EQUAL_STRING("", pass());
  uint32_t t1 = gNow;
  TEST_ASSERT_EQUAL_UINT32(t1, gSup.svc[SUPERVISOR_SVC_MQTT].brokerDownSinceMs);
  quiet_until(t1 + SUPERVISOR_BROKER_RESTART_MS - 1u);
  gNow = t1 + SUPERVISOR_BROKER_RESTART_MS;
  assert_broker_restart();

  TEST_ASSERT_EQUAL(3, gFake[SUPERVISOR_SVC_MQTT].starts);
  TEST_ASSERT_EQUAL(2, gFake[SUPERVISOR_SVC_MQTT].stops);
  // Only mqtt is touched: publisher and subscriber were never called.
  TEST_ASSERT_EQUAL(0, gFake[SUPERVISOR_SVC_PUBLISHER].calls);
  TEST_ASSERT_EQUAL(0, gFake[SUPERVISOR_SVC_SUBSCRIBER].calls);
}

void test_broker_restart_plan_is_mqtt_stop_then_start(void) {
  uint32_t t0 = mqtt_up_without_broker();
  supervisor_plan_t p;
  system_supervisor_plan(&gSup, &gFacts, t0 + SUPERVISOR_BROKER_RESTART_MS - 1u, &p);
  TEST_ASSERT_EQUAL(0, p.count);
  system_supervisor_plan(&gSup, &gFacts, t0 + SUPERVISOR_BROKER_RESTART_MS, &p);
  TEST_ASSERT_EQUAL(2, p.count);
  TEST_ASSERT_EQUAL(SUPERVISOR_SVC_MQTT, p.actions[0].svc);
  TEST_ASSERT_EQUAL(SUPERVISOR_OP_STOP, p.actions[0].op);
  TEST_ASSERT_EQUAL(SUPERVISOR_REASON_BROKER_UNREACHABLE, p.actions[0].reason);
  TEST_ASSERT_EQUAL(SUPERVISOR_SVC_MQTT, p.actions[1].svc);
  TEST_ASSERT_EQUAL(SUPERVISOR_OP_START, p.actions[1].op);
  TEST_ASSERT_EQUAL(SUPERVISOR_REASON_BROKER_UNREACHABLE, p.actions[1].reason);
}

void test_broker_connected_before_5_minutes_clears_the_wait(void) {
  uint32_t t0 = mqtt_up_without_broker();
  quiet_until(t0 + SUPERVISOR_BROKER_RESTART_MS - 1000u);
  ev(EV_MQTT_CONNECTED);
  gNow += 999;
  TEST_ASSERT_EQUAL_STRING("+pub +sub ", pass());
  TEST_ASSERT_FALSE(gSup.svc[SUPERVISOR_SVC_MQTT].brokerDown);
  quiet_until(gNow + 2u * SUPERVISOR_BROKER_RESTART_MS);  // connected: never restarted

  // The broker drops: publisher/subscriber stop, mqtt keeps reconnecting by
  // itself; a fresh 5 min wait starts at this pass.
  ev(EV_MQTT_DISCONNECTED);
  gNow += 1000;
  TEST_ASSERT_EQUAL_STRING("-pub -sub ", pass());
  uint32_t t1 = gNow;
  TEST_ASSERT_EQUAL_UINT32(t1, gSup.svc[SUPERVISOR_SVC_MQTT].brokerDownSinceMs);
  quiet_until(t1 + SUPERVISOR_BROKER_RESTART_MS - 1u);
  gNow = t1 + SUPERVISOR_BROKER_RESTART_MS;
  assert_broker_restart();
  TEST_ASSERT_FALSE(running(SUPERVISOR_SVC_PUBLISHER));
  TEST_ASSERT_FALSE(running(SUPERVISOR_SVC_SUBSCRIBER));
  TEST_ASSERT_EQUAL(1, gFake[SUPERVISOR_SVC_PUBLISHER].starts);
  TEST_ASSERT_EQUAL(1, gFake[SUPERVISOR_SVC_SUBSCRIBER].starts);

  // The restarted client connects: publisher and subscriber come back.
  ev(EV_MQTT_CONNECTED);
  gNow += 1000;
  TEST_ASSERT_EQUAL_STRING("+pub +sub ", pass());
}

void test_connected_broker_is_never_restarted(void) {
  system_supervisor_set_mqtt_auto_reconnect(&gSup, true);
  bring_all_up();
  quiet_until(gNow + 3600000u);  // 1 h connected
  TEST_ASSERT_EQUAL(1, gFake[SUPERVISOR_SVC_MQTT].starts);
  TEST_ASSERT_FALSE(gSup.svc[SUPERVISOR_SVC_MQTT].brokerDown);
}

void test_network_down_during_broker_wait_stops_mqtt_and_clears_the_wait(void) {
  uint32_t t0 = mqtt_up_without_broker();
  quiet_until(t0 + 200000u);
  ev(EV_NETWORK_DOWN);
  gNow += 1000;
  TEST_ASSERT_EQUAL_STRING("-mqtt ", pass());
  TEST_ASSERT_EQUAL(SUPERVISOR_REASON_NOT_WANTED, gActions[0].reason);
  TEST_ASSERT_FALSE(gSup.svc[SUPERVISOR_SVC_MQTT].brokerDown);
  quiet_until(gNow + 200000u);  // network away: nothing

  ev(EV_NETWORK_UP);
  gNow += 1000;
  TEST_ASSERT_EQUAL_STRING("+mqtt ", pass());
  gNow += 1000;
  TEST_ASSERT_EQUAL_STRING("", pass());  // fresh wait from here, not from t0
  uint32_t t1 = gNow;
  TEST_ASSERT_EQUAL_UINT32(t1, gSup.svc[SUPERVISOR_SVC_MQTT].brokerDownSinceMs);
  quiet_until(t1 + SUPERVISOR_BROKER_RESTART_MS - 1u);
  gNow = t1 + SUPERVISOR_BROKER_RESTART_MS;
  assert_broker_restart();
}

void test_network_flap_during_broker_wait_restarts_once_for_the_network(void) {
  uint32_t t0 = mqtt_up_without_broker();
  quiet_until(t0 + SUPERVISOR_BROKER_RESTART_MS - 1u);
  // Wait over and network flapped in the same pass: one restart, network reason.
  ev(EV_NETWORK_DOWN);
  ev(EV_NETWORK_UP);
  gNow += 1;
  TEST_ASSERT_EQUAL_STRING("-mqtt +mqtt ", pass());
  assert_actions(SUPERVISOR_REASON_NETWORK_RECONNECT, SUPERVISOR_REASON_NETWORK_RECONNECT);
  TEST_ASSERT_FALSE(gSup.svc[SUPERVISOR_SVC_MQTT].brokerDown);
  gNow += 1000;
  TEST_ASSERT_EQUAL_STRING("", pass());
  uint32_t t1 = gNow;
  quiet_until(t1 + SUPERVISOR_BROKER_RESTART_MS - 1u);
  gNow = t1 + SUPERVISOR_BROKER_RESTART_MS;
  assert_broker_restart();
}

void test_auto_reconnect_off_never_restarts_mqtt(void) {
  // setUp: system_supervisor_reset() leaves auto-reconnect off.
  TEST_ASSERT_FALSE(gSup.mqttAutoReconnect);
  ev(EV_NETWORK_UP);
  TEST_ASSERT_EQUAL_STRING("+mqtt ", pass());
  quiet_until(gNow + 3600000u);  // broker down for 1 h
  TEST_ASSERT_EQUAL(1, gFake[SUPERVISOR_SVC_MQTT].starts);
  TEST_ASSERT_EQUAL(0, gFake[SUPERVISOR_SVC_MQTT].stops);
  TEST_ASSERT_FALSE(gSup.svc[SUPERVISOR_SVC_MQTT].brokerDown);
}

void test_auto_reconnect_switched_off_ends_the_wait(void) {
  uint32_t t0 = mqtt_up_without_broker();
  system_supervisor_set_mqtt_auto_reconnect(&gSup, false);
  TEST_ASSERT_FALSE(gSup.svc[SUPERVISOR_SVC_MQTT].brokerDown);
  quiet_until(t0 + 2u * SUPERVISOR_BROKER_RESTART_MS);
  TEST_ASSERT_EQUAL(1, gFake[SUPERVISOR_SVC_MQTT].starts);
}

void test_broker_restart_failed_stop_stays_pending_and_is_retried(void) {
  uint32_t t0 = mqtt_up_without_broker();
  quiet_until(t0 + SUPERVISOR_BROKER_RESTART_MS - 1u);
  gFake[SUPERVISOR_SVC_MQTT].stopFailuresLeft = 1;
  gNow = t0 + SUPERVISOR_BROKER_RESTART_MS;
  TEST_ASSERT_EQUAL_STRING("-mqtt! ", pass());  // start skipped
  TEST_ASSERT_EQUAL(SUPERVISOR_STATUS_STOP_PENDING, gSup.svc[SUPERVISOR_SVC_MQTT].status);
  TEST_ASSERT_EQUAL(SUPERVISOR_REASON_BROKER_UNREACHABLE, gLastFailed.reason);
  TEST_ASSERT_EQUAL(SYS_ERR_TIMEOUT, gLastFailed.status);

  gNow += 1000;
  TEST_ASSERT_EQUAL_STRING("-mqtt +mqtt ", pass());
  assert_actions(SUPERVISOR_REASON_RETRY_STOP, SUPERVISOR_REASON_WANTED);
  TEST_ASSERT_EQUAL(1, gReports[SUPERVISOR_REPORT_RECOVERED]);
  TEST_ASSERT_FALSE(gSup.svc[SUPERVISOR_SVC_MQTT].brokerDown);

  gNow += 1000;
  TEST_ASSERT_EQUAL_STRING("", pass());
  uint32_t t1 = gNow;
  quiet_until(t1 + SUPERVISOR_BROKER_RESTART_MS - 1u);
  gNow = t1 + SUPERVISOR_BROKER_RESTART_MS;
  assert_broker_restart();
  TEST_ASSERT_EQUAL(0, gFake[SUPERVISOR_SVC_PUBLISHER].calls);
  TEST_ASSERT_EQUAL(0, gFake[SUPERVISOR_SVC_SUBSCRIBER].calls);
}

void test_broker_restart_failed_start_backs_off_then_waits_again(void) {
  uint32_t t0 = mqtt_up_without_broker();
  quiet_until(t0 + SUPERVISOR_BROKER_RESTART_MS - 1u);
  gFake[SUPERVISOR_SVC_MQTT].startResult = SYS_ERR_NO_MEMORY;
  gNow = t0 + SUPERVISOR_BROKER_RESTART_MS;
  TEST_ASSERT_EQUAL_STRING("-mqtt +mqtt! ", pass());
  TEST_ASSERT_TRUE(gSup.svc[SUPERVISOR_SVC_MQTT].backoff);
  gNow += 500;
  TEST_ASSERT_EQUAL_STRING("", pass());  // inside the 1 s backoff
  TEST_ASSERT_FALSE(gSup.svc[SUPERVISOR_SVC_MQTT].brokerDown);
  gFake[SUPERVISOR_SVC_MQTT].startResult = SYS_OK;
  gNow += 500;
  TEST_ASSERT_EQUAL_STRING("+mqtt ", pass());
  TEST_ASSERT_EQUAL(SUPERVISOR_REASON_WANTED, gActions[0].reason);
  gNow += 1000;
  TEST_ASSERT_EQUAL_STRING("", pass());
  uint32_t t1 = gNow;
  quiet_until(t1 + SUPERVISOR_BROKER_RESTART_MS - 1u);
  gNow = t1 + SUPERVISOR_BROKER_RESTART_MS;
  assert_broker_restart();
}

void test_broker_wait_survives_millis_wrap(void) {
  gNow = 0xFFFF0000u;  // the wait starts ~65 s before the wrap
  uint32_t t0 = mqtt_up_without_broker();
  quiet_until(t0 + SUPERVISOR_BROKER_RESTART_MS - 1u);  // wraps on the way
  TEST_ASSERT_TRUE(gNow < t0);
  gNow = t0 + SUPERVISOR_BROKER_RESTART_MS;
  assert_broker_restart();
}

void test_stale_connected_from_before_the_start_counts_as_no_broker(void) {
  // CONNECTED recorded before mqtt started (an older session; its DISCONNECTED
  // lost or not yet seen): not a connection of this mqtt task.
  system_supervisor_set_mqtt_auto_reconnect(&gSup, true);
  ev(EV_NETWORK_UP);
  ev(EV_MQTT_CONNECTED);
  TEST_ASSERT_EQUAL_STRING("+mqtt ", pass());
  gNow += 1000;
  TEST_ASSERT_EQUAL_STRING("", pass());
  uint32_t t0 = gNow;
  TEST_ASSERT_TRUE(gSup.svc[SUPERVISOR_SVC_MQTT].brokerDown);
  quiet_until(t0 + SUPERVISOR_BROKER_RESTART_MS - 1u);
  gNow = t0 + SUPERVISOR_BROKER_RESTART_MS;
  assert_broker_restart();
}

void test_track_broker_rules(void) {
  supervisor_service_t* m = &gSup.svc[SUPERVISOR_SVC_MQTT];
  ev(EV_NETWORK_UP);
  m->status = SUPERVISOR_STATUS_RUNNING;  // started at mqttGen 0
  system_supervisor_track_broker(&gSup, &gFacts, 100);
  TEST_ASSERT_FALSE(m->brokerDown);  // auto-reconnect off
  system_supervisor_set_mqtt_auto_reconnect(&gSup, true);
  system_supervisor_track_broker(&gSup, &gFacts, 100);
  TEST_ASSERT_TRUE(m->brokerDown);
  TEST_ASSERT_EQUAL_UINT32(100, m->brokerDownSinceMs);
  system_supervisor_track_broker(&gSup, &gFacts, 5000);
  TEST_ASSERT_EQUAL_UINT32(100, m->brokerDownSinceMs);  // keeps the first time
  ev(EV_MQTT_CONNECTED);
  system_supervisor_track_broker(&gSup, &gFacts, 5100);
  TEST_ASSERT_FALSE(m->brokerDown);  // connected
  ev(EV_MQTT_DISCONNECTED);
  system_supervisor_track_broker(&gSup, &gFacts, 6000);
  TEST_ASSERT_EQUAL_UINT32(6000, m->brokerDownSinceMs);
  m->status = SUPERVISOR_STATUS_STOP_PENDING;
  system_supervisor_track_broker(&gSup, &gFacts, 6100);
  TEST_ASSERT_FALSE(m->brokerDown);  // not running
  m->status = SUPERVISOR_STATUS_RUNNING;
  ev(EV_NETWORK_DOWN);
  system_supervisor_track_broker(&gSup, &gFacts, 6200);
  TEST_ASSERT_FALSE(m->brokerDown);  // network down
  system_supervisor_track_broker(NULL, &gFacts, 0);  // must not crash
  system_supervisor_track_broker(&gSup, NULL, 0);
  system_supervisor_set_mqtt_auto_reconnect(NULL, true);
}

void test_names(void) {
  TEST_ASSERT_EQUAL_STRING("broker unreachable", system_supervisor_reason_name(SUPERVISOR_REASON_BROKER_UNREACHABLE));
  TEST_ASSERT_EQUAL_STRING("mqtt", system_supervisor_service_name(SUPERVISOR_SVC_MQTT));
  TEST_ASSERT_EQUAL_STRING("publisher", system_supervisor_service_name(SUPERVISOR_SVC_PUBLISHER));
  TEST_ASSERT_EQUAL_STRING("subscriber", system_supervisor_service_name(SUPERVISOR_SVC_SUBSCRIBER));
  TEST_ASSERT_EQUAL_STRING("?", system_supervisor_service_name(SUPERVISOR_SVC_COUNT));
  TEST_ASSERT_EQUAL_STRING("broker reconnect", system_supervisor_reason_name(SUPERVISOR_REASON_BROKER_RECONNECT));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_facts_reset_and_equal);
  RUN_TEST(test_reconcile_reads_the_facts_once_per_pass);
  RUN_TEST(test_reconcile_without_read_facts_does_nothing);
  RUN_TEST(test_lost_mqtt_connected_next_pass_starts_publisher_and_subscriber);
  RUN_TEST(test_lost_network_up_next_pass_starts_mqtt);
  RUN_TEST(test_missed_network_down_up_pair_restarts_mqtt);
  RUN_TEST(test_missed_disconnected_connected_pair_restarts_only_subscriber);
  RUN_TEST(test_torn_snapshot_old_network_new_mqtt_converges_next_pass);
  RUN_TEST(test_sync_maps_module_states);
  RUN_TEST(test_sync_running_module_keeps_stop_pending);
  RUN_TEST(test_sync_ignores_bad_arguments);
  RUN_TEST(test_plan_null_arguments_give_empty_plan);
  RUN_TEST(test_boot_without_network_does_nothing);
  RUN_TEST(test_network_up_starts_only_mqtt);
  RUN_TEST(test_connected_starts_publisher_then_subscriber);
  RUN_TEST(test_up_and_connected_in_one_pass_waits_for_a_connect_of_the_new_mqtt);
  RUN_TEST(test_connected_during_the_mqtt_start_pass_is_used_by_the_next_pass);
  RUN_TEST(test_stale_connected_after_mqtt_restart_converges);
  RUN_TEST(test_stale_connected_after_mqtt_restart_not_collapsed_converges);
  RUN_TEST(test_disconnected_stops_publisher_and_subscriber_keeps_mqtt);
  RUN_TEST(test_network_down_stops_in_order_publisher_subscriber_mqtt);
  RUN_TEST(test_duplicate_network_down_is_harmless);
  RUN_TEST(test_fast_network_down_up_restarts_mqtt);
  RUN_TEST(test_fast_network_flap_with_stale_connected_does_not_start_pub_sub);
  RUN_TEST(test_fast_broker_reconnect_restarts_only_subscriber);
  RUN_TEST(test_subscriber_restart_reason_is_broker_reconnect);
  RUN_TEST(test_ten_fast_broker_flaps_end_with_one_of_each_running);
  RUN_TEST(test_ten_fast_network_flaps_end_converged);
  RUN_TEST(test_mqtt_stop_timeout_is_retried_next_pass);
  RUN_TEST(test_pending_mqtt_stop_never_followed_by_start_until_it_succeeds);
  RUN_TEST(test_pending_stop_retry_reason_then_start);
  RUN_TEST(test_subscriber_stop_timeout_does_not_block_mqtt_stop);
  RUN_TEST(test_pending_subscriber_stop_while_connected_restarts_after_retry);
  RUN_TEST(test_stop_failures_escalate_and_thin_out);
  RUN_TEST(test_retry_stop_announced_before_each_reported_attempt);
  RUN_TEST(test_failure_report_schedule);
  RUN_TEST(test_backoff_values);
  RUN_TEST(test_start_failure_backs_off_instead_of_spinning);
  RUN_TEST(test_backoff_survives_millis_wrap);
  RUN_TEST(test_backoff_dropped_while_not_wanted_so_a_long_idle_cannot_hold_a_start);
  RUN_TEST(test_expire_backoff_rules);
  RUN_TEST(test_publisher_start_failure_does_not_block_subscriber);
  RUN_TEST(test_uninitialised_mqtt_is_never_called_and_reported_once);
  RUN_TEST(test_unavailable_not_reported_while_not_wanted);
  RUN_TEST(test_uninitialised_publisher_subscriber_still_runs);
  RUN_TEST(test_skip_rules);
  RUN_TEST(test_apply_start_records_generations);
  RUN_TEST(test_broker_unreachable_restarts_mqtt_after_5_minutes_and_again_5_minutes_later);
  RUN_TEST(test_broker_restart_plan_is_mqtt_stop_then_start);
  RUN_TEST(test_broker_connected_before_5_minutes_clears_the_wait);
  RUN_TEST(test_connected_broker_is_never_restarted);
  RUN_TEST(test_network_down_during_broker_wait_stops_mqtt_and_clears_the_wait);
  RUN_TEST(test_network_flap_during_broker_wait_restarts_once_for_the_network);
  RUN_TEST(test_auto_reconnect_off_never_restarts_mqtt);
  RUN_TEST(test_auto_reconnect_switched_off_ends_the_wait);
  RUN_TEST(test_broker_restart_failed_stop_stays_pending_and_is_retried);
  RUN_TEST(test_broker_restart_failed_start_backs_off_then_waits_again);
  RUN_TEST(test_broker_wait_survives_millis_wrap);
  RUN_TEST(test_stale_connected_from_before_the_start_counts_as_no_broker);
  RUN_TEST(test_track_broker_rules);
  RUN_TEST(test_names);
  return UNITY_END();
}
