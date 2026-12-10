# 0017. Wi-Fi station as a tested state machine

- **Status:** Accepted
- **Date:** 2026-12-10
- **Related:** ISS-044, ISS-041, ISS-040, ADR 0014 (auto-reconnect rule)

## Context

The Wi-Fi station was a hand-written `switch` driven by Arduino events and a FreeRTOS retry
timer. `WiFi.begin()`'s result was ignored: when it failed at once (empty or over-long SSID,
a password the driver refuses, a driver error) no event ever came and the station waited in
CONNECTING forever, with MQTT off and nothing to notice it. The same code dropped an IP gained
while waiting to retry (no `NETWORK_UP`), went to CONNECTED without `NETWORK_UP` when the link
was already up, stayed "online" after losing the link with auto-reconnect off, and lost the
retry when the timer could not be started.

## Decision

Owner, 2026-12-10 (option B).

- The station logic is a pure transition function (`src/wifi_fsm.cpp`), host-tested over every
  state and event for auto-reconnect on and off, applied by the Wi-Fi task.
- A `WiFi.begin()` that fails at once retries after `reconnectTimeoutMs` (auto-reconnect on) or
  stops with a clear log line (off). The result is decided in pure code, including Arduino's
  stale `WL_CONNECTED` / `WL_CONNECT_FAILED` returns (the driver is asked directly).
- A 30 s limit covers an association that never completes. With auto-reconnect **on** it also
  covers an associated station that gets no IP (disconnect, retry). With auto-reconnect **off**
  an associated station without an IP **waits for DHCP indefinitely** and recovers when the IP
  arrives (owner, 2026-12-10).
- The retry timer is replaced by a deadline checked by the Wi-Fi task every second.
- An IP gained in any waiting state posts `NETWORK_UP`; `NETWORK_UP`/`NETWORK_DOWN` stay
  strictly paired.
- Once per second the task also reads the driver's link level; two bad readings in a row stand
  in for a lost disconnect or lost-IP event.
- An empty SSID leaves the station off; the hotspot and portal stay up and a config fault is
  shown. Wi-Fi passwords must be empty (open network) or 8-64 characters.

## Consequences

- No state waits on an event alone; every wait has a deadline, a level check, or is the
  intended "auto-reconnect off" stop.
- With auto-reconnect off the gateway gives up after a lost link or a failed first connect
  (for example a router that boots more slowly after a power cut) and needs a reboot or a portal
  save; only a missing IP is waited out.
- `/api/system` `wifiStatus` follows this state machine (true only with an IP); Arduino's own
  "connected" flag can stay true after a disconnect.
- The default Wi-Fi password is empty instead of `1234`, which no driver accepted.
