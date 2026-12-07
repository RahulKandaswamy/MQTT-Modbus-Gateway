#include "system_supervisor_plan.h"

#include <stddef.h>
#include <string.h>

/* Supervisor decisions: rules in include/system_supervisor_plan.h. Pure logic,
 * host-tested in test/test_system_supervisor. */

/* ------------------------------------------------------------------ facts */

void system_supervisor_facts_reset(supervisor_facts_t* f) {
  if (f == NULL) return;
  f->networkUp = false;
  f->mqttConnected = false;
  f->networkGen = 0;
  f->mqttGen = 0;
}

bool system_supervisor_facts_apply(supervisor_facts_t* f, supervisor_event_t ev) {
  if (f == NULL) return false;
  bool changed;
  switch (ev) {
    case SUPERVISOR_EVENT_NETWORK_UP:
      f->networkUp = true;
      f->networkGen++;
      return true;
    case SUPERVISOR_EVENT_NETWORK_DOWN:
      changed = f->networkUp;
      f->networkUp = false;
      return changed;
    case SUPERVISOR_EVENT_MQTT_CONNECTED:
      f->mqttConnected = true;
      f->mqttGen++;
      return true;
    case SUPERVISOR_EVENT_MQTT_DISCONNECTED:
      changed = f->mqttConnected;
      f->mqttConnected = false;
      return changed;
  }
  return false;
}

bool system_supervisor_facts_equal(const supervisor_facts_t* a, const supervisor_facts_t* b) {
  if (a == NULL || b == NULL) return a == b;
  return a->networkUp == b->networkUp && a->mqttConnected == b->mqttConnected &&
         a->networkGen == b->networkGen && a->mqttGen == b->mqttGen;
}

/* --------------------------------------------------------------- services */

static bool valid_id(supervisor_service_id_t id) {
  return (unsigned)id < (unsigned)SUPERVISOR_SVC_COUNT;
}

void system_supervisor_reset(supervisor_t* s) {
  if (s == NULL) return;
  memset(s, 0, sizeof(*s));
  for (unsigned i = 0; i < SUPERVISOR_SVC_COUNT; i++) s->svc[i].status = SUPERVISOR_STATUS_STOPPED;
  system_supervisor_facts_reset(&s->seen);
  s->seenValid = false;
  s->mqttAutoReconnect = false;
}

void system_supervisor_set_mqtt_auto_reconnect(supervisor_t* s, bool on) {
  if (s == NULL) return;
  s->mqttAutoReconnect = on;
  if (!on) s->svc[SUPERVISOR_SVC_MQTT].brokerDown = false;
}

void system_supervisor_sync(supervisor_t* s, supervisor_service_id_t id, supervisor_mod_state_t m) {
  if (s == NULL || !valid_id(id)) return;
  supervisor_service_t* v = &s->svc[id];
  switch (m) {
    case SUPERVISOR_MOD_UNINITIALISED:
      v->status = SUPERVISOR_STATUS_UNAVAILABLE;
      break;
    case SUPERVISOR_MOD_IDLE:
      v->status = SUPERVISOR_STATUS_STOPPED;
      break;
    case SUPERVISOR_MOD_RUNNING:
      if (v->status != SUPERVISOR_STATUS_STOP_PENDING) v->status = SUPERVISOR_STATUS_RUNNING;
      break;
  }
}

/* ------------------------------------------------------------------- plan */

typedef struct {
  bool want;
  bool restart;
  supervisor_reason_t restartReason;
} desire_t;

static void add(supervisor_plan_t* p, supervisor_service_id_t id, supervisor_op_t op, supervisor_reason_t r) {
  if (p->count >= SUPERVISOR_MAX_ACTIONS) return; /* cannot happen: one stop + one start per service */
  p->actions[p->count].svc = id;
  p->actions[p->count].op = op;
  p->actions[p->count].reason = r;
  p->count++;
}

/* The wrap-safe compare is only valid within 2^31 ms of retryAtMs; the backoff
 * is short (<= SUPERVISOR_BACKOFF_MAX_MS) and system_supervisor_expire_backoff()
 * clears it on the first pass after it ended, so it never gets that old. */
static bool backoff_expired(const supervisor_service_t* v, uint32_t nowMs) {
  return (int32_t)(nowMs - v->retryAtMs) >= 0;
}

static bool backoff_active(const supervisor_service_t* v, uint32_t nowMs) {
  return v->backoff && !backoff_expired(v, nowMs);
}

/* The facts show a broker connection made by the mqtt task started last (a
 * CONNECTED from before that start belongs to an older task, or is stale). */
static bool own_connection(const supervisor_service_t* m, const supervisor_facts_t* f) {
  return f->mqttConnected && f->mqttGen != m->startMqttGen;
}

/* Wait timed by system_supervisor_track_broker(), which clears it every pass
 * the condition does not hold, so it is never older than one pass past
 * SUPERVISOR_BROKER_RESTART_MS: the unsigned difference cannot wrap. */
static bool broker_wait_over(const supervisor_t* s, uint32_t nowMs) {
  const supervisor_service_t* m = &s->svc[SUPERVISOR_SVC_MQTT];
  return m->brokerDown && (uint32_t)(nowMs - m->brokerDownSinceMs) >= SUPERVISOR_BROKER_RESTART_MS;
}

/* Desired state of every service for facts f (rules in the header). */
static void desires(const supervisor_t* s, const supervisor_facts_t* f, uint32_t nowMs,
                    desire_t d[SUPERVISOR_SVC_COUNT]) {
  const supervisor_service_t* m = &s->svc[SUPERVISOR_SVC_MQTT];
  const supervisor_service_t* sub = &s->svc[SUPERVISOR_SVC_SUBSCRIBER];
  memset(d, 0, sizeof(desire_t) * SUPERVISOR_SVC_COUNT);

  bool mqttRuns = f->networkUp && m->status == SUPERVISOR_STATUS_RUNNING;
  d[SUPERVISOR_SVC_MQTT].want = f->networkUp;
  if (mqttRuns && m->startNetworkGen != f->networkGen) {
    d[SUPERVISOR_SVC_MQTT].restart = true;
    d[SUPERVISOR_SVC_MQTT].restartReason = SUPERVISOR_REASON_NETWORK_RECONNECT;
  } else if (mqttRuns && s->mqttAutoReconnect && !own_connection(m, f) && broker_wait_over(s, nowMs)) {
    d[SUPERVISOR_SVC_MQTT].restart = true;
    d[SUPERVISOR_SVC_MQTT].restartReason = SUPERVISOR_REASON_BROKER_UNREACHABLE;
  }

  /* The broker session counts only if mqtt keeps running through this pass and
   * the connection was made by this mqtt task. */
  bool mqttKeeps = mqttRuns && !d[SUPERVISOR_SVC_MQTT].restart;
  bool sessionUp = mqttKeeps && own_connection(m, f);

  d[SUPERVISOR_SVC_PUBLISHER].want = sessionUp;
  d[SUPERVISOR_SVC_SUBSCRIBER].want = sessionUp;
  d[SUPERVISOR_SVC_SUBSCRIBER].restart = sessionUp && sub->status == SUPERVISOR_STATUS_RUNNING &&
                                         sub->startMqttGen != f->mqttGen;
  d[SUPERVISOR_SVC_SUBSCRIBER].restartReason = SUPERVISOR_REASON_BROKER_RECONNECT;
}

void system_supervisor_expire_backoff(supervisor_t* s, const supervisor_facts_t* f, uint32_t nowMs) {
  if (s == NULL || f == NULL) return;
  desire_t d[SUPERVISOR_SVC_COUNT];
  desires(s, f, nowMs, d);
  for (unsigned i = 0; i < SUPERVISOR_SVC_COUNT; i++) {
    supervisor_service_t* v = &s->svc[i];
    if (v->backoff && (!d[i].want || backoff_expired(v, nowMs))) v->backoff = false;
  }
}

void system_supervisor_track_broker(supervisor_t* s, const supervisor_facts_t* f, uint32_t nowMs) {
  if (s == NULL || f == NULL) return;
  supervisor_service_t* m = &s->svc[SUPERVISOR_SVC_MQTT];
  bool waiting = s->mqttAutoReconnect && f->networkUp && m->status == SUPERVISOR_STATUS_RUNNING &&
                 !own_connection(m, f);
  if (!waiting) {
    m->brokerDown = false;
  } else if (!m->brokerDown) {
    m->brokerDown = true;
    m->brokerDownSinceMs = nowMs;
  }
}

void system_supervisor_plan(const supervisor_t* s, const supervisor_facts_t* f, uint32_t nowMs,
                            supervisor_plan_t* out) {
  if (out == NULL) return;
  memset(out, 0, sizeof(*out));
  if (s == NULL || f == NULL) return;

  desire_t d[SUPERVISOR_SVC_COUNT];
  desires(s, f, nowMs, d);

  static const supervisor_service_id_t kStopOrder[SUPERVISOR_SVC_COUNT] = {
      SUPERVISOR_SVC_PUBLISHER, SUPERVISOR_SVC_SUBSCRIBER, SUPERVISOR_SVC_MQTT};
  static const supervisor_service_id_t kStartOrder[SUPERVISOR_SVC_COUNT] = {
      SUPERVISOR_SVC_MQTT, SUPERVISOR_SVC_PUBLISHER, SUPERVISOR_SVC_SUBSCRIBER};

  bool stopPlanned[SUPERVISOR_SVC_COUNT] = {false, false, false};

  for (unsigned i = 0; i < SUPERVISOR_SVC_COUNT; i++) {
    supervisor_service_id_t id = kStopOrder[i];
    const supervisor_service_t* v = &s->svc[id];
    if (v->status == SUPERVISOR_STATUS_UNAVAILABLE) {
      if (d[id].want) out->unavailableMask |= SUPERVISOR_SVC_BIT(id);
      continue;
    }
    if (v->status == SUPERVISOR_STATUS_STOP_PENDING) {
      add(out, id, SUPERVISOR_OP_STOP, SUPERVISOR_REASON_RETRY_STOP);
      stopPlanned[id] = true;
    } else if (v->status == SUPERVISOR_STATUS_RUNNING && (!d[id].want || d[id].restart)) {
      add(out, id, SUPERVISOR_OP_STOP, d[id].want ? d[id].restartReason : SUPERVISOR_REASON_NOT_WANTED);
      stopPlanned[id] = true;
    }
  }

  for (unsigned i = 0; i < SUPERVISOR_SVC_COUNT; i++) {
    supervisor_service_id_t id = kStartOrder[i];
    const supervisor_service_t* v = &s->svc[id];
    if (!d[id].want || v->status == SUPERVISOR_STATUS_UNAVAILABLE) continue;
    if (v->status != SUPERVISOR_STATUS_STOPPED && !stopPlanned[id]) continue; /* keeps running */
    if (backoff_active(v, nowMs)) {
      out->backoffMask |= SUPERVISOR_SVC_BIT(id);
      continue;
    }
    add(out, id, SUPERVISOR_OP_START, d[id].restart ? d[id].restartReason : SUPERVISOR_REASON_WANTED);
  }
}

bool system_supervisor_skip(const supervisor_action_t* a, uint8_t failedMask) {
  if (a == NULL || !valid_id(a->svc)) return true;
  if (failedMask & SUPERVISOR_SVC_BIT(a->svc)) return true;
  /* publisher/subscriber need a running mqtt */
  if (a->op == SUPERVISOR_OP_START && a->svc != SUPERVISOR_SVC_MQTT &&
      (failedMask & SUPERVISOR_SVC_BIT(SUPERVISOR_SVC_MQTT))) {
    return true;
  }
  return false;
}

void system_supervisor_apply(supervisor_t* s, const supervisor_action_t* a, sys_status_t result,
                             const supervisor_facts_t* f, uint32_t nowMs) {
  if (s == NULL || a == NULL || f == NULL || !valid_id(a->svc)) return;
  supervisor_service_t* v = &s->svc[a->svc];

  if (result == SYS_OK) {
    v->failures = 0;
    v->backoff = false;
    v->brokerDown = false; /* stopped, or a new session: the broker wait starts over */
    if (a->op == SUPERVISOR_OP_START) {
      v->status = SUPERVISOR_STATUS_RUNNING;
      v->startNetworkGen = f->networkGen;
      v->startMqttGen = f->mqttGen;
    } else {
      v->status = SUPERVISOR_STATUS_STOPPED;
    }
    return;
  }

  if (v->failures < UINT32_MAX) v->failures++;
  if (a->op == SUPERVISOR_OP_START) {
    /* status stays STOPPED (the module refused or could not create the task) */
    v->backoff = true;
    v->retryAtMs = nowMs + system_supervisor_backoff_ms(v->failures);
  } else {
    v->status = SUPERVISOR_STATUS_STOP_PENDING;
  }
}

uint32_t system_supervisor_backoff_ms(uint32_t failures) {
  if (failures == 0) return 0;
  uint32_t ms = SUPERVISOR_BACKOFF_BASE_MS;
  for (uint32_t i = 1; i < failures && ms < SUPERVISOR_BACKOFF_MAX_MS; i++) ms *= 2u;
  return ms > SUPERVISOR_BACKOFF_MAX_MS ? SUPERVISOR_BACKOFF_MAX_MS : ms;
}

bool system_supervisor_should_report_failure(uint32_t failures) {
  if (failures == 0) return false;
  if (failures <= SUPERVISOR_PERSISTENT_FAILURES) return true;
  return (failures & (failures - 1u)) == 0;
}

/* -------------------------------------------------------------- one pass */

static void report(const supervisor_io_t* io, const supervisor_report_t* r) {
  if (io->report != NULL) io->report(r, io->ctx);
}

static void report_init(supervisor_report_t* r, supervisor_report_kind_t kind, const supervisor_facts_t* f) {
  memset(r, 0, sizeof(*r));
  r->kind = kind;
  r->status = SYS_OK;
  r->facts = f;
}

uint8_t system_supervisor_reconcile(supervisor_t* s, const supervisor_facts_t* f, uint32_t nowMs,
                                    const supervisor_io_t* io) {
  if (s == NULL || f == NULL || io == NULL || io->get_state == NULL || io->call == NULL) return 0;

  for (unsigned i = 0; i < SUPERVISOR_SVC_COUNT; i++) {
    supervisor_service_id_t id = (supervisor_service_id_t)i;
    system_supervisor_sync(s, id, io->get_state(id, io->ctx));
  }

  supervisor_report_t r;
  if (!s->seenValid || !system_supervisor_facts_equal(&s->seen, f)) {
    report_init(&r, SUPERVISOR_REPORT_FACTS, f);
    report(io, &r);
    s->seen = *f;
    s->seenValid = true;
  }

  system_supervisor_track_broker(s, f, nowMs);
  system_supervisor_expire_backoff(s, f, nowMs);
  supervisor_plan_t plan;
  system_supervisor_plan(s, f, nowMs, &plan);

  for (unsigned i = 0; i < SUPERVISOR_SVC_COUNT; i++) {
    supervisor_service_t* v = &s->svc[i];
    if ((plan.unavailableMask & SUPERVISOR_SVC_BIT(i)) && !v->unavailableReported) {
      report_init(&r, SUPERVISOR_REPORT_UNAVAILABLE, f);
      r.svc = (supervisor_service_id_t)i;
      report(io, &r);
      v->unavailableReported = true;
    }
  }

  uint8_t failedMask = 0;
  uint8_t failedCalls = 0;
  for (uint8_t i = 0; i < plan.count; i++) {
    const supervisor_action_t* a = &plan.actions[i];
    if (system_supervisor_skip(a, failedMask)) continue;

    uint32_t failuresBefore = s->svc[a->svc].failures;
    /* A stuck stop is retried every pass: announce the retry on the same thinning
     * schedule as the failure report it may produce (attempt failuresBefore + 1). */
    uint32_t attempt = (failuresBefore < UINT32_MAX) ? failuresBefore + 1u : failuresBefore;
    if (a->reason != SUPERVISOR_REASON_RETRY_STOP || system_supervisor_should_report_failure(attempt)) {
      report_init(&r, SUPERVISOR_REPORT_ACTION, f);
      r.svc = a->svc;
      r.op = a->op;
      r.reason = a->reason;
      r.failures = failuresBefore;
      report(io, &r);
    }

    sys_status_t st = io->call(a->svc, a->op, io->ctx);
    system_supervisor_apply(s, a, st, f, nowMs);
    const supervisor_service_t* v = &s->svc[a->svc];

    if (st != SYS_OK) {
      failedMask |= SUPERVISOR_SVC_BIT(a->svc);
      failedCalls++;
      if (system_supervisor_should_report_failure(v->failures)) {
        report_init(&r, SUPERVISOR_REPORT_FAILED, f);
        r.svc = a->svc;
        r.op = a->op;
        r.reason = a->reason;
        r.status = st;
        r.failures = v->failures;
        r.persistent = v->failures >= SUPERVISOR_PERSISTENT_FAILURES;
        report(io, &r);
      }
    } else if (failuresBefore > 0) {
      report_init(&r, SUPERVISOR_REPORT_RECOVERED, f);
      r.svc = a->svc;
      r.op = a->op;
      r.reason = a->reason;
      r.failures = failuresBefore;
      report(io, &r);
    }
  }
  return failedCalls;
}

const char* system_supervisor_service_name(supervisor_service_id_t id) {
  switch (id) {
    case SUPERVISOR_SVC_MQTT: return "mqtt";
    case SUPERVISOR_SVC_PUBLISHER: return "publisher";
    case SUPERVISOR_SVC_SUBSCRIBER: return "subscriber";
    case SUPERVISOR_SVC_COUNT: break;
  }
  return "?";
}

const char* system_supervisor_reason_name(supervisor_reason_t r) {
  switch (r) {
    case SUPERVISOR_REASON_WANTED: return "wanted";
    case SUPERVISOR_REASON_NOT_WANTED: return "not wanted";
    case SUPERVISOR_REASON_RETRY_STOP: return "retry stop";
    case SUPERVISOR_REASON_NETWORK_RECONNECT: return "network reconnect";
    case SUPERVISOR_REASON_BROKER_RECONNECT: return "broker reconnect";
    case SUPERVISOR_REASON_BROKER_UNREACHABLE: return "broker unreachable";
  }
  return "?";
}
