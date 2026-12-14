---
name: mqtt-contract
description: The MQTT interface of this gateway - telemetry, status/LWT and command topics and payloads, QoS/retain rules, what counts as a breaking change, and the safety rules for commands. Use when changing mqtt_service, publisher, subscriber, alert_service, or anything that changes what goes over MQTT.
---

# MQTT contract

The MQTT topics and payloads are a public interface (see `docs/VERSIONING.md`): SCADA,
dashboards and cloud rules are built against them. Change them deliberately.

## Current contract (as implemented)

| Purpose | Topic | Payload | QoS | Retain | Source |
|---|---|---|---|---|---|
| Telemetry, one per PUBLISH tag | tag `topic` from tag config | `{"id":<tagId>,"ts":<ms since boot>,"type":"telemetry","value":<v>}` | 1 | no | `publisher.cpp` |
| Gateway online | `<clientId>/MQTT-YT-300` | `{"value":1}` | 1 | yes | `mqtt_service.cpp` onConnect |
| Gateway offline (LWT) | `<clientId>/MQTT-YT-300` | `{"value":0}` | 1 | yes | broker, on unclean disconnect |
| Command, one per SUBSCRIBE tag | tag `topic` | `{"value":<v>}`, checked by `subscriber_command_decode()` | sub 1 | retained ignored unless the tag sets `acceptRetained` | `subscriber.cpp` |
| Alerts (module disabled) | `XP/TW-1/ALERTS` (hardcoded) | `{"type":"alert","severity":..,"message":..,"ts":..}` | 1 | yes | `alert_service.cpp` |

`value` JSON type follows the tag `dataType`: BOOL → `true/false`, integer types → number,
FLOAT32 → number, STRING → string. Commands (ADR 0019, `subscriber_command.cpp`): BOOL also
accepts `0`/`1`; integers must be integral and in range (`5.0` ok, `5.5`/out of range
rejected); FLOAT32 finite and in float range; strings, `null`, duplicate `value` keys and
payloads over 511 bytes rejected. The connection is always a clean session, so commands queued
by the broker while the gateway was offline are never delivered (`mqtt.cleanSession` ignored).
A topic over 127 chars is dropped, never cut.

Publishing: every `publishIntervalMs` all valid PUBLISH tags are sent (no report by
exception yet). Invalid tags are skipped silently.

Known gaps (fix, don't copy): `ts` is uptime not wall-clock; no quality field; graceful
disconnect leaves the retained status at 1; no command acknowledgement (write results are
only logged).

## Change classification

| Change | Level (pre-1.0 → post-1.0) |
|---|---|
| Rename/remove a payload key, change a value's type or unit, change a topic pattern, change status/LWT topic or values, change command format | breaking: MINOR in 0.x, MAJOR from 1.0 |
| Add an optional payload key, add a new topic (e.g. an ack or health topic) | feature: PATCH in 0.x, MINOR from 1.0 |
| Fix behaviour to match this contract | fix: PATCH |

Every contract change updates this file and adds a CHANGELOG entry (mark breaking ones
`BREAKING CHANGE:` in the commit footer).

## Rules for new MQTT code

1. **Commands are dangerous.** Writes move real actuators.
   - Ignore messages with the retain flag set unless a tag opts in.
   - Validate type and range against the tag before dispatching; reject, don't clamp.
   - Only tags with `access` WRITE_ONLY or READ_WRITE accept commands.
   - Report the result (planned: an ack topic with tagId, status and the written value).
2. **Status must be truthful.** On graceful stop publish `{"value":0}` retained before
   disconnecting, so the broker does not keep showing "online".
3. **Never block the MQTT callback task.** `onMessage` copies into a queue with timeout 0.
4. **Bounded payloads.** `MQTT_MAX_TOPIC_LENGTH` 128, `MQTT_MAX_PAYLOAD_LENGTH` 512. Reject
   (and log once) anything longer instead of truncating JSON.
5. **No secrets in topics or payloads**, no per-message INFO logs.
6. **Disconnected ≠ drop silently.** Until store-and-forward exists, count dropped messages
   and expose the counter (e.g. in `/api/system`).

## Testing

Payload building and command parsing belong in host-testable code (see `native-testing`):
for each data type test the JSON produced and the JSON accepted, including wrong types,
out-of-range numbers, missing `value`, oversized payloads and retained messages.
On hardware: `mosquitto_sub -v -t '#'` against a local broker shows everything the
gateway sends.
