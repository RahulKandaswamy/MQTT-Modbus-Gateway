# Open questions

Decisions that only the owner can make. Each lists the options and what it blocks.
When answered: record the answer here in one line, then move it into an ADR
(`docs/decisions/`) if it is a design decision or into `ISSUES.md` if it is work, and
delete the entry.

---

### Q-001 · Retained / queued MQTT commands
A retained command, or one queued by the broker while the gateway was offline, is delivered
again on every reconnect and re-writes the actuator.
Options: (a) ignore retained commands always · (b) ignore by default, per-tag opt-in
(`acceptRetained: true`) · (c) accept, but only if newer than a timestamp in the payload.
Recommendation: (b). Blocks: ISS-013.

### Q-002 · Tag configuration schema
Today: a flat list of tags, each with its own topic and Modbus settings.
Options: (a) keep the flat list, add fields as needed · (b) restructure into
`devices` (slave id, port, timeouts, word order default) → `tags`, so block reads, per-slave
health and per-device defaults fit naturally; READ_WRITE tags get separate publish and
command topics.
(b) is a breaking change (0.x MINOR bump) but is cheaper now than after v1.0.
Recommendation: (b), before v1.0. Blocks: FEAT-002, FEAT-003, ISS-012 design.

### Q-003 · MQTT topic and payload scheme
Today: every tag has a free-form topic; status topic is `<clientId>/MQTT-YT-300`; no command
acknowledgement.
Options: (a) keep free-form topics, add an ack topic per command · (b) structured scheme
under a configurable prefix, e.g. `<prefix>/<gatewayId>/telemetry/<tag>`,
`.../cmd/<tag>`, `.../cmd/<tag>/ack`, `.../status`, `.../health`, keeping free-form topics
as an option for existing integrations.
Blocks: ISS-009 (reporting), ISS-013 (acks), FEAT-005, FEAT-006, FEAT-009.

### Q-004 · Network hardware roadmap
Which uplinks must the product support: Wi-Fi only, Ethernet (which PHY/chip: W5500,
LAN8720…), LTE (which modem), and in what priority order for failover?
Blocks: FEAT-011, and how the network module is structured.

### Q-005 · Firmware update path
Options: portal upload (`/api/update`) · remote pull over HTTPS triggered by MQTT ·
both. Also: signed images (secure boot / signature check) yes/no, and rollback after a
failed health check (recommended yes).
Blocks: ISS-018, ISS-023, FEAT-008.

### Q-006 · Time source
NTP only, or does the board have (or will it get) an RTC for timestamps while offline?
What timestamp format in payloads: epoch ms, ISO 8601?
Blocks: FEAT-005, FEAT-001 ordering.

### Q-007 · Portal security level
Options: (a) basic auth, forced password change on first login · (b) per-device credentials
(printed on a label, derived from MAC + secret) · (c) HTTPS on the device (cert handling,
memory cost). Combinations possible.
Blocks: ISS-017.

### Q-008 · Store-and-forward
Where to buffer while offline (RAM, PSRAM ring, LittleFS), how much (hours / message
count), which messages (telemetry only, or alerts too), replay order and rate limit.
Blocks: FEAT-001.

### Q-009 · Setup hotspot behaviour
Options: always on (today) · only when no STA config or STA fails for N minutes · on button
press / for N minutes after boot. Plus SSID/password per device.
Blocks: ISS-020, ISS-021 (fewer channel problems if the AP is off in normal operation).

### Q-010 · Issue tracker
Keep `ISSUES.md` in the repo, or move to GitHub Issues/Projects (needs `gh` installed so
agents can read issues)?
Recommendation: repo file until a second developer joins.

### Q-011 · Where the repository lives
Not decided (owner, 2026-11-29). Configured remotes: `origin` = the owner's public GitHub
repo, `upstream` = the company repo (pull-only). Options: (a) the public personal repo ·
(b) a new private repo (personal or organisation) · (c) the company repo or another
company-hosted server.
Until answered: nothing is pushed, work is merged locally (`STATUS.md`).
Blocks: PRs and CI runs, branch protection, the push steps of the release process
(`docs/VERSIONING.md` §3–4), GitHub Releases (ISS-027), Q-010. Depending on the answer,
ADR 0001 (public repo without company history) may need to be superseded.

### Q-012 · Safe mode when a recovery step crashes
Safe mode (ADR 0012) skips only the field services; config load, the web server, the hotspot
and the Wi-Fi station still run, so a crash inside one of them (e.g. a config file that crashes
the parser) keeps restarting with the portal unreachable. Options: (a) after N further crashes in
safe mode, ignore the config files and boot with built-in defaults (portal login `admin`/`admin`,
files untouched, a portal save fixes them) · (b) skip the Wi-Fi station in safe mode, keep only
the hotspot · (c) accept it.
Recommendation: (a), possibly with (b).
Blocks: ISS-042.
