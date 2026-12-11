#ifndef SYSTEM_SUPERVISOR_PLAN_H
#define SYSTEM_SUPERVISOR_PLAN_H

/**
 * @file system_supervisor_plan.h
 * @brief Host-testable decisions of the service supervisor (ISS-006, ADR 0010).
 *
 * No Arduino / FreeRTOS dependencies. include/system_supervisor.h is the
 * FreeRTOS adapter: it runs system_supervisor_reconcile() on its own task,
 * with the link getters and the real start/stop functions injected through
 * supervisor_io_t.
 *
 * Level-triggered (ISS-040): the facts below (network up, broker connected,
 * plus a generation counter per "up") are read from the network and mqtt
 * modules' getters (wifi_get_link, mqtt_get_link) once at the start of every
 * pass, through io->read_facts. Events carry no state: app_event_handler only
 * wakes the supervisor. Every pass compares the facts with the services' real
 * state and does what is missing, so a lost wake-up, a lost event (event_post
 * gave up on a full default loop queue), a burst of events or a stop that
 * timed out cannot leave a service in the wrong state: the next pass corrects
 * it, at the latest the periodic tick (SUPERVISOR_TICK_MS). A DOWN + UP or
 * DISCONNECTED + CONNECTED pair that was missed entirely still shows as a
 * changed generation.
 *
 * Desired state (one pass, from one snapshot of the facts):
 *   mqtt        runs while the network is up. If the network went down and up
 *               again since mqtt was started (networkGen changed, e.g. both
 *               events arrived while a pass was busy), it is restarted, as the
 *               old event-driven code did on DOWN + UP.
 *   publisher,  run while mqtt keeps running through this pass (running, not
 *   subscriber  restarted) and the broker is connected with a connection made
 *               by this mqtt task (mqttGen changed since mqtt was started; a
 *               CONNECTED from before an mqtt restart does not count).
 *   subscriber  is restarted when mqttGen changed since it was started: it
 *               subscribes only at task start, and a broker reconnect that
 *               collapsed into "still connected" may have lost the
 *               subscriptions (clean session).
 *   publisher   is not restarted on a reconnect: it holds no session state, it
 *               only enqueues to mqtt, which drops messages while disconnected.
 *   mqtt        is also restarted (stop, then start with the same settings; no
 *               re-init) when the user's MQTT auto-reconnect is on and the
 *               network is up, mqtt runs, but no broker connection of this mqtt
 *               task exists for SUPERVISOR_BROKER_RESTART_MS (ISS-043): recovers
 *               an esp-mqtt client stuck in its reconnect loop. The wait is timed
 *               by system_supervisor_track_broker() from the first pass that sees
 *               the condition; any change of it (connected, network down, mqtt
 *               stopped or restarted) ends the wait, so the next restart is at
 *               least SUPERVISOR_BROKER_RESTART_MS after the previous one. With
 *               auto-reconnect off nothing is done (the user's choice: mqtt stays
 *               disconnected). A network reconnect restart takes precedence.
 *
 * Plan order: stops first (publisher, subscriber, mqtt), then starts (mqtt,
 * publisher, subscriber). A service is never started while its stop is
 * pending: STOP_PENDING plans a stop (retry) before any start.
 *
 * Failures:
 *   stop failed (SYS_ERR_TIMEOUT)  -> STOP_PENDING, retried on every pass.
 *   start failed                   -> stays STOPPED, retried after a backoff
 *                                     (system_supervisor_backoff_ms). The
 *                                     backoff is dropped once it has ended or
 *                                     while the service is not wanted, so a
 *                                     later start is never held back by it.
 *   module not initialised (boot init failed) -> UNAVAILABLE: never started or
 *                                     stopped; reported once when wanted.
 *   After a failed action, the rest of the pass skips that service (and the
 *   starts of publisher/subscriber if mqtt failed).
 * Consecutive failures are counted per service and reported as errors on a
 * thinning schedule (system_supervisor_should_report_failure); from
 * SUPERVISOR_PERSISTENT_FAILURES on they are flagged persistent (ISS-005 will
 * act on that).
 */

#include <stdbool.h>
#include <stdint.h>

#include "system_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------ facts */

/* Each (level, generation) pair comes from one getter call, so it is
 * consistent; the two pairs are read one after the other (see
 * io->read_facts). */
typedef struct {
  bool networkUp;      /* wifi_get_link up: NETWORK_UP announced, no DOWN since */
  bool mqttConnected;  /* mqtt_get_link connected: CONNECTED announced, no DISCONNECTED since */
  uint32_t networkGen; /* wifi gotIpCount: +1 per NETWORK_UP (wraps; only compared for equality) */
  uint32_t mqttGen;    /* mqtt connectCount: +1 per MQTT_CONNECTED */
} supervisor_facts_t;

/* All false / zero. */
void system_supervisor_facts_reset(supervisor_facts_t* f);

bool system_supervisor_facts_equal(const supervisor_facts_t* a, const supervisor_facts_t* b);

/* --------------------------------------------------------------- services */

typedef enum {
  SUPERVISOR_SVC_MQTT = 0,
  SUPERVISOR_SVC_PUBLISHER = 1,
  SUPERVISOR_SVC_SUBSCRIBER = 2,
  SUPERVISOR_SVC_COUNT
} supervisor_service_id_t;

/* Module state as read from the service's getter. */
typedef enum {
  SUPERVISOR_MOD_UNINITIALISED = 0, /* *_STATE_DEINITIALIZED: init failed or not run */
  SUPERVISOR_MOD_IDLE,              /* INITIALIZED or STOPPED */
  SUPERVISOR_MOD_RUNNING            /* RUNNING (also after a stop that timed out) */
} supervisor_mod_state_t;

/* The supervisor's view of a service. Range 910 (firmware-conventions §1). */
typedef enum {
  SUPERVISOR_STATUS_UNAVAILABLE = 910, /* not initialised: never started/stopped */
  SUPERVISOR_STATUS_STOPPED = 911,
  SUPERVISOR_STATUS_RUNNING = 912,
  SUPERVISOR_STATUS_STOP_PENDING = 913 /* a stop failed; task may still run */
} supervisor_status_t;

typedef struct {
  supervisor_status_t status;
  uint32_t startNetworkGen; /* facts at the last successful start */
  uint32_t startMqttGen;
  uint32_t failures;        /* consecutive failed start/stop calls, saturating */
  uint32_t retryAtMs;       /* no start before this time, if backoff */
  bool backoff;
  bool unavailableReported;
  /* mqtt only: running without a broker connection of its own since
   * brokerDownSinceMs (valid while brokerDown). */
  bool brokerDown;
  uint32_t brokerDownSinceMs;
} supervisor_service_t;

typedef struct {
  supervisor_service_t svc[SUPERVISOR_SVC_COUNT];
  supervisor_facts_t seen; /* facts of the previous pass (change reports) */
  bool seenValid;
  bool mqttAutoReconnect; /* user's MQTT auto-reconnect setting (fixed after boot) */
} supervisor_t;

/* Restart mqtt after this long without a broker connection (auto-reconnect on,
 * network up, mqtt running). Owner decision, ISS-043. */
#define SUPERVISOR_BROKER_RESTART_MS 300000u

/* Every service STOPPED, no failures, nothing seen, auto-reconnect off. */
void system_supervisor_reset(supervisor_t* s);

/* Set the user's MQTT auto-reconnect setting (mqtt_config_t.autoReconnect).
 * Off: the broker-unreachable restart never fires. Call once after reset. */
void system_supervisor_set_mqtt_auto_reconnect(supervisor_t* s, bool on);

/* Merge the module's real state into the supervisor's view:
 *   UNINITIALISED -> UNAVAILABLE
 *   IDLE          -> STOPPED
 *   RUNNING       -> RUNNING, but STOP_PENDING stays STOP_PENDING (a stop that
 *                    timed out leaves the module RUNNING). */
void system_supervisor_sync(supervisor_t* s, supervisor_service_id_t id, supervisor_mod_state_t m);

/* ------------------------------------------------------------------- plan */

typedef enum { SUPERVISOR_OP_STOP = 0, SUPERVISOR_OP_START = 1 } supervisor_op_t;

typedef enum {
  SUPERVISOR_REASON_WANTED = 0,        /* start: should run and does not */
  SUPERVISOR_REASON_NOT_WANTED,        /* stop: should not run */
  SUPERVISOR_REASON_RETRY_STOP,        /* stop: the previous stop failed */
  SUPERVISOR_REASON_NETWORK_RECONNECT, /* mqtt restart: network went down and up */
  SUPERVISOR_REASON_BROKER_RECONNECT,  /* subscriber restart: new broker connection */
  SUPERVISOR_REASON_BROKER_UNREACHABLE /* mqtt restart: no broker connection for
                                          SUPERVISOR_BROKER_RESTART_MS */
} supervisor_reason_t;

typedef struct {
  supervisor_service_id_t svc;
  supervisor_op_t op;
  supervisor_reason_t reason;
} supervisor_action_t;

#define SUPERVISOR_MAX_ACTIONS (2 * SUPERVISOR_SVC_COUNT)

typedef struct {
  supervisor_action_t actions[SUPERVISOR_MAX_ACTIONS];
  uint8_t count;
  uint8_t unavailableMask; /* bit per service: wanted but UNAVAILABLE */
  uint8_t backoffMask;     /* bit per service: wanted, start delayed by backoff */
} supervisor_plan_t;

#define SUPERVISOR_SVC_BIT(id) ((uint8_t)(1u << (unsigned)(id)))

/* Ordered actions that bring the services to the desired state for facts f
 * (rules in the file comment). Pure: changes nothing in s. Any NULL argument:
 * empty plan. */
void system_supervisor_plan(const supervisor_t* s, const supervisor_facts_t* f, uint32_t nowMs,
                            supervisor_plan_t* out);

/* Clear a start backoff that has ended (nowMs >= retryAtMs) or whose service is
 * not wanted for facts f. Called by reconcile before planning, every pass, so
 * retryAtMs is never compared after the 2^31 ms wrap window (~24.8 days). */
void system_supervisor_expire_backoff(supervisor_t* s, const supervisor_facts_t* f, uint32_t nowMs);

/* Time the broker-unreachable wait of mqtt. Starts it (brokerDownSinceMs =
 * nowMs) on the first pass with auto-reconnect on, network up, mqtt RUNNING and
 * no broker connection made by this mqtt task (facts not connected, or the
 * CONNECTED is from before mqtt's start); clears it otherwise. Called by
 * reconcile after sync and before planning, every pass, so the wait never
 * outlives SUPERVISOR_BROKER_RESTART_MS by more than one pass and the elapsed
 * time (nowMs - brokerDownSinceMs, unsigned) is safe across the millis wrap. */
void system_supervisor_track_broker(supervisor_t* s, const supervisor_facts_t* f, uint32_t nowMs);

/* true if action a must be skipped because an earlier action of this pass
 * failed (failedMask: bit per service). */
bool system_supervisor_skip(const supervisor_action_t* a, uint8_t failedMask);

/* Record the result of an executed action (f = the snapshot the plan used). */
void system_supervisor_apply(supervisor_t* s, const supervisor_action_t* a, sys_status_t result,
                             const supervisor_facts_t* f, uint32_t nowMs);

#define SUPERVISOR_BACKOFF_BASE_MS 1000u
#define SUPERVISOR_BACKOFF_MAX_MS 30000u
#define SUPERVISOR_PERSISTENT_FAILURES 5u

/* Delay before the next start after `failures` consecutive failures (>= 1):
 * 1 s, 2 s, 4 s, ... capped at SUPERVISOR_BACKOFF_MAX_MS. 0 for 0. */
uint32_t system_supervisor_backoff_ms(uint32_t failures);

/* Report failure number n (1-based)? 1..SUPERVISOR_PERSISTENT_FAILURES, then
 * powers of two (8, 16, 32, ...), so a stuck service keeps logging, less often. */
bool system_supervisor_should_report_failure(uint32_t failures);

/* -------------------------------------------------------------- one pass */

typedef enum {
  SUPERVISOR_REPORT_FACTS = 0,   /* facts changed since the previous pass (facts set) */
  SUPERVISOR_REPORT_ACTION,      /* about to call start/stop (svc, op, reason, failures so
                                    far); a RETRY_STOP only when
                                    should_report_failure(failures + 1) */
  SUPERVISOR_REPORT_FAILED,      /* the call failed (status, failures, persistent) */
  SUPERVISOR_REPORT_RECOVERED,   /* first success after failures (failures = count before) */
  SUPERVISOR_REPORT_UNAVAILABLE  /* wanted but not initialised; once per service */
} supervisor_report_kind_t;

typedef struct {
  supervisor_report_kind_t kind;
  supervisor_service_id_t svc;
  supervisor_op_t op;
  supervisor_reason_t reason;
  sys_status_t status;
  uint32_t failures;
  bool persistent;
  const supervisor_facts_t* facts;
} supervisor_report_t;

typedef struct {
  /* Fill *out with the current link facts (out is reset to all false / zero
   * before the call). Called once per pass, first. Must not block. */
  void (*read_facts)(supervisor_facts_t* out, void* ctx);
  supervisor_mod_state_t (*get_state)(supervisor_service_id_t id, void* ctx);
  sys_status_t (*call)(supervisor_service_id_t id, supervisor_op_t op, void* ctx); /* start/stop */
  void (*report)(const supervisor_report_t* r, void* ctx);                         /* may be NULL */
  void* ctx;
} supervisor_io_t;

/* One reconcile pass: read the facts once (io->read_facts; that snapshot is
 * used for the whole pass, later changes wait for the next pass), sync every
 * service from io->get_state, report changed facts, time the broker wait,
 * expire backoffs, plan, report newly unavailable services, execute the plan
 * in order (skipping per system_supervisor_skip) and apply each result.
 * Returns the number of failed calls. s or io NULL, or read_facts, get_state
 * or call NULL: does nothing, 0. */
uint8_t system_supervisor_reconcile(supervisor_t* s, uint32_t nowMs, const supervisor_io_t* io);

const char* system_supervisor_service_name(supervisor_service_id_t id);
const char* system_supervisor_reason_name(supervisor_reason_t r);

#ifdef __cplusplus
}
#endif

#endif
