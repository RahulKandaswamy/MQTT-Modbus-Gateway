# How the gateway reacts to network and broker changes

When Wi-Fi or the MQTT broker comes and goes, the gateway must start and stop its MQTT
services (MQTT client, publisher, subscriber). This document explains how that works, in six
stages, and compares each stage with how it worked before ISS-006 / ISS-005.

Decisions behind it: ADR 0010 (task lifecycle and supervisor), ADR 0011 (facts instead of an
event queue), ADR 0012 (watchdogs).

## The whole path in one picture

```
 Stage 1           Stage 2              Stage 3            Stage 4            Stage 5          Stage 6
 SOURCE            DELIVERY             HANDLER            DECISION           ACTION           SAFETY NET

 Wi-Fi task ─┐                                                                                  monitor
             ├──► event loop ──► app_event_handler ──► supervisor ──► mqtt / publisher /    watches the
 MQTT client ┘    (IDF task)     "write it down,        "what should     subscriber          supervisor and
                                   wake supervisor"      run now?"       start / stop        every service
```

---

## Stage 1: Where the events come from

Four events matter:

| Event | Sent when | Sent by |
|---|---|---|
| `NETWORK_UP` | the gateway got an IP address from the access point | Wi-Fi task |
| `NETWORK_DOWN` | the IP or the access point was lost | Wi-Fi task |
| `MQTT_CONNECTED` | the broker accepted the connection | MQTT client |
| `MQTT_DISCONNECTED` | the broker connection was lost or closed | MQTT client |

Modbus also sends `MODBUS_NETWORK_DOWN` when all its slaves are down and `MODBUS_NETWORK_UP` when
the first comes back (ADR 0015); today these only produce a log line.

| | Before | Now |
|---|---|---|
| MQTT events | `CONNECTED` and `DISCONNECTED` could come unpaired: stopping the client (`forceStop`) sends no `DISCONNECTED`, so the gateway could think it was still connected | Always in pairs: a flag remembers whether `CONNECTED` was sent, and the stop sends the matching `DISCONNECTED` itself (`src/mqtt_service.cpp` `announce_connected/disconnected`) |
| Wi-Fi stop | the Wi-Fi task was killed (`vTaskDelete`), its `NETWORK_DOWN` could be lost | the task ends itself and sends `NETWORK_DOWN` on the way out (`wifi_task_cleanup`) |
| A connect during a stop | could still announce "connected" | ignored while the MQTT task is stopping |

**Why:** the next stages trust these events. An unpaired event means a service that runs when
it should not, or never runs again.

---

## Stage 2: Delivery through the event loop

Every event goes through ESP-IDF's default event loop: `event_post()` puts it in a queue, and
one IDF task (`sys_evt`) hands it to our handler.

| | Before | Now |
|---|---|---|
| Delivery | same: `event_post()`, waits up to 500 ms if the queue is full, then gives up | unchanged |

**Weak spot (still open, ISS-040):** if the queue stays full for 500 ms the event is dropped and
nobody notices. A lost `MQTT_CONNECTED` would keep the publisher stopped for the whole session.
The planned fix is in "Next steps" below.

---

## Stage 3: The handler: write it down, wake the supervisor

`app_event_handler()` (`src/main.cpp`) runs on the shared IDF event task. Wi-Fi and every other
system event use the same task, so the handler must finish in microseconds.

```
 event arrives
      │
      ▼
 app_event_handler()
      │  calls system_supervisor_notify()
      ▼
 ┌───────────────────────────────┐        ┌──────────────┐
 │ facts (under a spinlock)      │        │ wake-up flag │──► supervisor task
 │  networkUp      true/false    │        │ (semaphore,  │
 │  networkGen     +1 per UP     │        │  never waits)│
 │  mqttConnected  true/false    │        └──────────────┘
 │  mqttGen        +1 per CONNECT│
 └───────────────────────────────┘
```

| | Before | Now |
|---|---|---|
| What the handler did | started and stopped the services itself (`mqtt_start()`, `publisher_stop()`, ...) | only records the facts and wakes the supervisor |
| Time spent | a stop could wait for a task: the event loop, and with it all Wi-Fi events, stalled | microseconds, never waits |

**Why the counters (`networkGen`, `mqttGen`):** if the network goes down and up again before the
supervisor looks, `networkUp` is `true` both times and nothing seems to have changed. The counter
went up, so the supervisor still knows the link was renewed and MQTT must reconnect.

---

## Stage 4: The decision: what should run right now?

The supervisor task (`src/system_supervisor.cpp`) wakes up on every notify, and at least once a
second. It copies the facts and decides with fixed rules (pure code in
`src/system_supervisor_plan.cpp`, 56 host tests):

| Service | Should run when |
|---|---|
| MQTT client | the network is up; restarted (same settings) if auto-reconnect is on and the broker stayed unreachable for 5 min (ADR 0014) |
| publisher | MQTT runs **and** the broker is connected (by this MQTT client, not an older one) |
| subscriber | same as publisher; restarted after every new broker connection, so subscriptions are renewed |

It compares that with what actually runs and plans the difference:
**stop first** (publisher, subscriber, MQTT), **then start** (MQTT, publisher, subscriber).

| | Before | Now |
|---|---|---|
| How a change was handled | each event triggered its action immediately, in arrival order | the supervisor looks at the current situation and plans once |
| 10 flaps in one second | 10 stops and starts, overlapping | collapse into one decision |
| A first design (ADR 0010) | | an event queue to the supervisor; replaced (ADR 0011) because it could overflow during a long stop |

---

## Stage 5: The action: start and stop that really finish

Each service runs its task through the shared helper `system_task` (`src/system_task.cpp`).

```
 supervisor: mqtt_stop()                      mqtt task
   │  set "please stop" ──────────────────────► sees it at its next check (≤ 1 s)
   │  wait (bounded, up to 23 s) ◄──────────── cleans up, ends itself
   ▼
 SYS_OK: really stopped → may start again
 timeout: marked "stop pending" → stop retried every pass, start refused until it succeeds
```

| | Before | Now |
|---|---|---|
| `stop()` | set a flag and returned at once | waits until the task has really ended (with a time limit) |
| Quick stop then start | a second task started while the first still ran: duplicate telemetry, the old MQTT task disconnecting the new session | `start()` refuses while an old task is alive; at most one task per service |
| Stopping MQTT | `disconnect()` could wait forever | `forceStop()`, bounded |
| A start that fails | retried on the next event only | retried with backoff: 1 s, 2 s, 4 s, ... up to 30 s |
| Queued MQTT commands | could be written to actuators after a reconnect | dropped when the subscriber restarts |

---

## Stage 6: The safety net: watchdogs

Added with ISS-005 (ADR 0012). A monitor task keeps one software watchdog per task.

| Task | Limit | If it misses it |
|---|---|---|
| supervisor | 15 s | gateway restarts, the restart names the task |
| Wi-Fi task | 15 s | same |
| MQTT task | 90 s | same |
| publisher, subscriber | 10 s, 30 s | same |
| the monitor itself, both CPU cores | 10 s (hardware watchdog) | hardware reset |

The supervisor can legitimately wait 37 s for stops; while it waits it keeps signalling "alive"
every second, so only a call that truly hangs trips its watchdog.

| | Before | Now |
|---|---|---|
| A hung supervisor or service | nothing noticed; the gateway looked alive and sent no data | restart within the limit, crash counted, safe mode after 3 in a row |
| A hung library task (eModbus worker) | nothing noticed; old values published as valid | values expire after their maximum age; a Modbus worker silent while requests wait restarts the gateway (ADR 0014) |

---

## Example: the broker drops for 15 seconds

| Time | Event | Supervisor does |
|---|---|---|
| 0 s | all running | nothing |
| 10 s | `MQTT_DISCONNECTED` | stops publisher and subscriber; keeps the MQTT client (it reconnects by itself) |
| 25 s | `MQTT_CONNECTED` (counter 1 → 2) | starts publisher and subscriber; the subscriber subscribes again |

Before: the same events started and stopped the services directly inside the event loop; a
fast drop-and-return could leave two publishers running and duplicate every telemetry message.

---

## Summary: before vs now

| Stage | Before | Now |
|---|---|---|
| 1 Source | events could come unpaired | always paired |
| 2 Delivery | event loop, may drop when full | same (ISS-040 open) |
| 3 Handler | did the start/stop work itself, blocked the event loop | writes down facts, wakes the supervisor |
| 4 Decision | react to each event in order | one supervisor decides from the current situation |
| 5 Action | stop did not wait; duplicate tasks | stop waits, start refuses while a task lives |
| 6 Safety net | none | per-task watchdogs, hardware watchdog, safe mode |

## Next steps (open issues)

1. **ISS-040**: make a lost event harmless. The MQTT and Wi-Fi modules expose their current
   state and counters; the supervisor reads them on every pass, and events only wake it up.
2. **ISS-044 / ISS-041**: Wi-Fi state machine holes (a failed `WiFi.begin()` never retries; an
   IP gained while waiting to retry is dropped).
3. **ISS-046**: Modbus events are posted from inside a library callback, which may block it.
