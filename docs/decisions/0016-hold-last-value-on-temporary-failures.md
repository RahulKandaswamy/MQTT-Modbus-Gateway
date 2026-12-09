# 0016. A temporary read failure keeps the last good value

- **Status:** Accepted
- **Date:** 2026-12-09
- **Related:** ISS-048, ADR 0014 (amends: "a read that cannot be sent marks its tag invalid at
  once"), ADR 0015 (resolves its "flaky slave flips" consequence)

## Context

With per-slave health (ADR 0015) a slave goes DOWN only after 3 failures in a row. A slave that
answers every other request (weak RS485 line, missing termination, busy slave, timeout too
short) therefore stays UP, and each single failure marked its tags invalid at once: the value
was published on some cycles and missing on others, which is hard to diagnose in the field.

## Decision

Owner, 2026-12-09.

- Every failed read is reported to acquisition as **temporary** or **final**.
  - Temporary: no usable answer (timeout, CRC, broken frame, gateway 0A/0B), a server ID
    mismatch (another slave's late reply), `ACKNOWLEDGE`/`BUSY` replies ("try again later"), a
    full request queue, a Modbus lock timeout.
  - Final: an exception reply refusing the request (illegal function, address, value, device
    failure), a reply the decoder rejects (wrong length, NaN, ...), a read refused by the
    configuration, Modbus not initialised, an unexplained library error.
- A **temporary** failure leaves the tag untouched: value, valid flag and timestamp stay, and
  the value keeps being published. It does not refresh the value's age.
- A **final** failure marks the tag invalid at once, as before.
- The upper bounds stay: the maximum age since the last good reply (ADR 0014) and the
  slave-DOWN sweep (ADR 0015).

## Consequences

- A slave that misses some replies no longer makes its values flicker; a slave that stops
  answering still goes invalid after 3 failures (DOWN) or at the latest at the maximum age.
- MQTT consumers see the held value with the `ts` of the last good reply. `ts` is uptime, not
  wall-clock time (FEAT-005), so a single message does not tell its age; a consumer sees `ts`
  stop moving, or compares it with other tags.
- The DOWN rule is applied from a latch: every slave that went DOWN since the last check has its
  tags invalidated, even if it already answers again (safe side: a tag that got a good reply in
  between is invalid until its next read, about one scan).
- A slave beyond the 32 tracked (ADR 0015) never goes DOWN, so its failures stay final.
- A slave that answers only `BUSY` forever is alive for the health rules; its tags are held
  until the maximum age, then invalid.
- Until ISS-009 separates read and write tokens, a write that times out keeps the read value,
  and a write refused with an exception still invalidates it.
