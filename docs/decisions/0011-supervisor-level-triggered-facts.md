# 0011. Supervisor reconciles level-triggered facts instead of an event queue

- **Status:** Accepted
- **Date:** 2026-12-04
- **Related:** ISS-006, ISS-040, ADR 0010 (amends its supervisor mechanism)

## Context

ADR 0010 decided that `app_event_handler` forwards events to a queue and a supervisor task
handles them in order. While implementing it, a queue turned out to be the wrong mechanism:
it can overflow while the supervisor waits for a slow stop (up to ~37 s per flap), and an
event-by-event replay does work that a later event already undoes.

## Decision

The event handler records the latest facts (network up, broker connected) plus a generation
counter for each (incremented on every NETWORK_UP / MQTT_CONNECTED) under a lock, and wakes the
supervisor with a non-blocking semaphore give. The supervisor runs a pure reconcile on every
wake-up and every second: mqtt runs while the network is up; publisher and subscriber run while
the broker is connected to the current mqtt session; stops first (publisher, subscriber, mqtt),
then starts (mqtt, publisher, subscriber). A changed generation since a service started
restarts it where state is per session (subscriber after a broker reconnect, mqtt after a
network flap). Stops that timed out are retried every pass; no start until they succeed;
failed starts back off up to 30 s. The rest of ADR 0010 (shared helper, single runtime caller
of start/stop, non-blocking handler) stands.

## Consequences

- Nothing to overflow; any number of events between two passes collapse into one decision.
- A lost wake-up costs at most one tick. An event lost before it reaches the handler
  (`event_post` failing on a full default loop queue) is not recovered: ISS-040 moves the
  facts into the mqtt and network modules (level + generation getters).
- The decision logic is host-tested with flap sequences (`test_system_supervisor`).
- One supervisor pass can block up to ~37 s in the worst case; the ISS-005 watchdog must
  allow for it.
