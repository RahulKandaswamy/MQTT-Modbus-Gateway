# 0015. Modbus health per slave, one read in flight per tag

- **Status:** Accepted
- **Date:** 2026-12-08
- **Related:** ISS-010, ISS-040, ISS-043, ADR 0014

## Context

The Modbus service kept one health flag for the whole bus. Any timeout posted
`MODBUS_NETWORK_DOWN` and `SYSTEM_FAULT`, the next good reply from any slave posted `UP`, so one
dead and one live slave flipped it several times per scan, from the eModbus worker, into the
event loop that also carries the Wi-Fi and MQTT events. Every tag was polled every scan whether
or not its last request was answered: a dead slave's timeouts (2 s each) filled the eModbus
queue (100) and healthy slaves' requests were refused.

## Decision

Owner, 2026-12-08.

- **Every request outcome is classified.** A good or a refused answer (exception reply, a reply
  our decoder rejects) means the slave is **alive**. No usable answer (timeout, CRC, length,
  function code mismatch, gateway 0A/0B) counts **against** the slave. Local errors (queue full,
  refused request, lock timeout) say nothing about it, and neither does a server ID mismatch (on
  RS485 usually another slave's late reply landing in this request's window).
- **Per-slave state.** A slave goes **DOWN** after 3 failures in a row; any answer makes it
  **UP** at once. While DOWN, its tags are marked invalid at once and not polled, except one
  **probe** request per period: 10 s, doubling up to 5 min. The probe rotates over the slave's
  tags that reach the bus (so one tag the device ignores cannot keep it DOWN), and a probe that
  never reached the bus (queue full, lock timeout) is given back.
- **One read in flight per tag.** A tag is not polled again while its last read is pending;
  the mark is cleared by any response, or after the tag's maximum age (ADR 0014).
- **Events.** `MODBUS_NETWORK_DOWN` only when all tracked slaves are DOWN (cable, adapter,
  baud rate), `MODBUS_NETWORK_UP` when the first comes back; posted from the dispatcher task.
  No per-error events and no `SYSTEM_FAULT` from Modbus. Slave changes are logged with the slave
  id, at most one line per slave per 10 s; a later line states the current state and how many
  changes were not logged.

## Consequences

- A dead slave costs one timeout per probe instead of one per tag per scan; healthy slaves keep
  their scan and their values; the event loop is no longer flooded.
- A slave that answers only every other request never reaches 3 failures in a row: it stays UP
  and its tags flip valid/invalid. A "degraded" state can be added if that shows up in the field.
- Up to 32 distinct slave IDs are tracked; more are always polled, and then "all slaves down"
  is never reported.
- A failed write still counts for the slave and still invalidates the tag (ISS-009).
- `SYSTEM_FAULT` now has no producer in the Modbus module; an alert for a dead bus would map
  `MODBUS_NETWORK_DOWN`.
