# 0019. Retained and broker-queued commands are ignored unless a tag opts in

- **Status:** Accepted
- **Date:** 2026-12-12
- **Related:** Q-001 (answered: option b), ISS-013, ISS-014

## Context

Write commands over MQTT are used in production: a value published to a tag's command topic
is written to a Modbus RTU slave. Two kinds of "old" command reach the gateway again after a
reconnect and re-write the actuator, possibly hours after it was sent:

- **retained** commands: the broker keeps the last one per topic and delivers it on every
  subscribe (every reconnect, every subscriber restart);
- **queued** commands: with `mqtt.cleanSession: false` (the default in
  `data/system_config.json`) and QoS 1, the broker holds commands sent while the gateway was
  offline and delivers them on reconnect, without the retain flag.

Options were (a) always ignore them, (b) ignore by default with a per-tag opt-in, (c) accept
only if newer than a timestamp in the payload (needs timestamps from every sender).

## Decision

Option (b), owner, 2026-12-12.

- A command delivered with the retain flag is **ignored and logged** (WARN, topic and tag),
  unless the tag has `acceptRetained: true` (new optional tag field, default `false`).
- Broker-queued commands are not acted on either: the gateway must not receive commands
  that were queued while it was offline. How (a clean session for the connection, or the
  command subscriptions at QoS 0, which brokers do not queue) is a technical choice made and
  documented in the ISS-013 fix; it must not depend on the user's `cleanSession` setting.
- Independent of this decision, every command value is checked against the tag's data type
  and range before anything goes to the bus (70000 into a UINT16 is rejected, not wrapped);
  rejected commands are logged. Acknowledgements over MQTT wait for Q-003 (ISS-009).
- ISS-014 (qos and retain swapped in `onMessage`) must be fixed first, or the retain flag
  read here is wrong.

## Consequences

- An actuator is written only by a command sent while the gateway is online, unless the user
  explicitly allows retained commands for that tag.
- A sender that relied on retained commands to set a value after the gateway boots must set
  `acceptRetained: true` on those tags (CHANGELOG upgrade note).
- New tag field: goes through the `config-schema-change` checklist (parser, validation,
  defaults, portal form).
