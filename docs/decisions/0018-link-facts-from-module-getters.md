# 0018. The supervisor reads link facts from the modules; events only wake it

- **Status:** Accepted
- **Date:** 2026-12-11
- **Related:** ISS-040, ADR 0011 (amends where its facts come from), ADR 0017

## Context

ADR 0011 made the supervisor reconcile level-triggered facts (network up, broker connected,
one generation counter each). The facts were written by `app_event_handler` from the
`NETWORK_UP/DOWN` and `MQTT_CONNECTED/DISCONNECTED` events. `event_post()` gives up after
500 ms when the default event loop queue is full, so an event could be lost before it
reached the handler, and the facts stayed wrong until the next event of that kind: a lost
`MQTT_CONNECTED` left publisher and subscriber stopped for the whole session (connected,
healthy tasks, no telemetry, no watchdog), a lost `NETWORK_UP` left MQTT down until the next
Wi-Fi flap.

## Decision

The module that owns a link holds its truth; the event is only a wake-up.

- mqtt: `mqtt_get_link(&connected, &connectCount)`. `connected` is true from an announced
  CONNECTED (accepted, never during a stop) until the matching DISCONNECTED (broker, or the
  task cleanup after `forceStop()`); `connectCount` +1 per announced connection.
- network: `wifi_get_link(&up, &gotIpCount)`. `up` is true from an announced NETWORK_UP
  (station entered GOT_IP) until the matching NETWORK_DOWN; `gotIpCount` +1 per NETWORK_UP.
- Each pair is updated under the module's spinlock **before** the event is posted, read as
  one snapshot, valid before init (false / 0), never reset during a boot (wraps; compared
  with `!=`).
- The supervisor's reconcile reads both getters once at the start of every pass
  (`supervisor_io_t.read_facts`), on a wake-up or the 1 s tick. `system_supervisor_notify()`
  only gives the wake-up semaphore. The planner rules of ADR 0011 are unchanged; the
  counters keep their meaning (a changed counter = a new link, even if a DOWN+UP or
  DISCONNECTED+CONNECTED pair was missed).
- A failed post logs a WARN ("... post failed, supervisor polls the link (ISS-040)").

## Consequences

- A lost link event costs at most one supervisor tick (`SUPERVISOR_TICK_MS`, 1 s) instead of
  a session.
- The two getters are not read atomically together. A torn read looks like the two modules'
  events arriving in another order, which separate tasks never guaranteed; every resulting
  action is a start or stop that the next pass re-checks (worst case one extra mqtt restart
  or resubscribe; `test_torn_snapshot_old_network_new_mqtt_converges_next_pass`).
- The adapter order (publish, then post; read the getters in the pass) runs only on the
  target; host tests cover the pure parts (`test_mqtt_link`, `test_wifi_link`,
  `test_system_supervisor`). The fault build's `fault drop-event <event>` checks it on
  hardware (checklist test 31).
- `supervisor_event_t` and `system_supervisor_facts_apply()` are gone; `reconcile()` takes
  no facts argument.
