# 0014. Values expire, a hung Modbus worker restarts, MQTT reconnects with the user's settings

- **Status:** Accepted
- **Date:** 2026-12-07
- **Related:** ISS-043, ISS-039, ADR 0011 (adds a supervisor rule), ADR 0012

## Context

A tag became invalid only when a reply reported an error. With no reply at all (a request that
was never sent, a reply dropped from a full queue, a hung eModbus worker) it kept its last
value marked valid, and the publisher sent it every interval forever. The library tasks
(eModbus worker, esp-mqtt) have no watchdog of ours: a task blocked on a lock or socket starves
nothing, and our own tasks keep beating. An esp-mqtt reconnect loop that stops working is not
noticed either.

## Decision

Owner, 2026-12-07.

- **Maximum age.** A valid tag whose last good read is older than
  `max(3 × scan interval, 10 s, (Modbus read tags + 1) × Modbus timeout + scan interval)` is
  marked invalid (checked on every acquisition loop pass, at most about 0.5 s late), so it is no longer published (the existing rule for invalid
  tags; the MQTT format does not change). A read that cannot be sent marks its tag invalid at
  once. A later good reply makes it valid again; `ts` stays the time of the last good read.
- **Hung eModbus worker.** If requests are pending and no reply or timeout of any kind arrived
  for `max(3 × timeout + frame time at the configured baud rate + callback time + idle-check
  age, 10 s)` (about 14.4 s at 9600 baud and 2 s timeout; the start-up log shows it), the gateway restarts through
  `system_restart()` ("health_watchdog (modbus)", counted as a crash).
- **MQTT connection restart.** With `mqtt.autoReconnect` on, the network up and MQTT running, a
  broker that stays unreachable for 5 minutes makes the supervisor stop and start the MQTT
  connection with exactly the user's settings (nothing reloaded or changed). At most once per
  5 minutes. With `autoReconnect` off nothing happens: the user chose that. The same rule of
  respecting `autoReconnect = false` applies to Wi-Fi.
- The web server's liveness belongs to ISS-039, not to this decision.

## Consequences

- No value is published as valid for longer than its maximum age without a fresh reply.
- MQTT consumers see a tag go quiet, not a quality flag; a `quality` field would be an MQTT
  contract change (a separate feature).
- A broker that is wrong or down for good causes one MQTT restart and a few log lines every
  5 minutes.
- On a bus where `tags × timeout` is much larger than the scan interval (ISS-010), a reply that
  waited in the eModbus queue gets a fresh timestamp when it is processed, so the age limit
  cannot catch an old reading there; ISS-010 (no re-queueing while pending) closes that.
