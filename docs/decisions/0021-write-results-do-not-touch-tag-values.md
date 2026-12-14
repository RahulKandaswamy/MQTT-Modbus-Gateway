# 0021. Write results are logged and never change a tag's read value

- **Status:** Accepted
- **Date:** 2026-12-12
- **Related:** ISS-009, ISS-013, ADR 0015 and ADR 0016 (amends their write bullets), ADR 0019

## Context

eModbus requests used the tag ID as the token for reads and writes alike, so a reply could
not be told apart. A write refused by the slave with an exception (e.g. illegal data value)
reached acquisition as a read failure and marked the tag invalid, although its read value
was correct; it also ended the tag's pending read. ADR 0015 ("a failed write still counts for
the slave and still invalidates the tag") and ADR 0016 (last bullet) recorded this as a known
gap until ISS-009.

## Decision

- Write requests carry `MODBUS_TOKEN_WRITE_BIT` (0x80000000) in the eModbus token; reads use
  the tag ID. Tag IDs are capped at `TAG_ID_MAX` (2147483647) so the bit is free.
- A reply or error for a write token posts **nothing** to acquisition: the tag keeps its read
  value, valid flag, timestamp and pending read. The result is logged with the written value:
  INFO "Write <value> to <tag> confirmed by slave N" for the echo, WARN "Write <value> to <tag>
  failed: ..." for an exception, a timeout or an unexpected reply. Up to 5 lines per tag per
  second, separate from the read errors; results beyond that are counted and reported on the
  tag's next line, and a hidden failure with no later line is written as a summary from the
  dispatcher's health pass, so a failure is never the silent last event.
- Slave health (ADR 0015) is unchanged: a write timeout or exception still counts for or
  against the slave exactly like a read.
- Acknowledgements over MQTT are not part of this decision (Q-003, ISS-009).

## Consequences

- A refused command no longer makes a good reading invalid in telemetry.
- The sender of a command only learns the result from the gateway log until Q-003 adds an
  acknowledgement topic.
- The read path no longer sees write replies, so a write cannot end a pending read early.
