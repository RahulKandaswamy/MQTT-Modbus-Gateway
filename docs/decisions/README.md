# Architecture decision records

One file per decision: `NNNN-short-title.md`, numbered in order, copied from
`0000-template.md`. An accepted ADR is not edited later except for its status line; a
changed decision gets a new ADR that says `Supersedes NNNN`, and the old one becomes
`Superseded by NNNN`.

| ADR | Decision | Status |
|---|---|---|
| [0001](0001-public-repo-without-company-history.md) | Public repo without company history | Accepted |
| [0002](0002-semver-and-simplified-git-flow.md) | SemVer + simplified Git Flow | Accepted |
| [0003](0003-git-tag-is-the-version-source.md) | Git tag is the single version source | Accepted (not implemented: ISS-026) |
| [0004](0004-json-config-on-littlefs.md) | Configuration as JSON files on LittleFS | Accepted (pre-existing) |
| [0005](0005-module-scoped-agents-and-repo-state.md) | Module-scoped agents, project state in the repo | Accepted |
| [0006](0006-portal-built-into-firmware.md) | Web portal built into the firmware | Accepted |
| [0007](0007-fail-safe-boot.md) | Fail-safe boot: recovery path first, field services may fail | Accepted |
| [0008](0008-configuration-persistence.md) | Configuration persistence: atomic saves, strict save, tolerant load | Accepted |
| [0009](0009-bounded-request-body-receive.md) | Own bounded receive loop for request bodies, no multipart uploads | Accepted |
| [0010](0010-task-lifecycle-and-supervisor.md) | Shared task lifecycle helper and a supervisor task | Accepted (supervisor mechanism amended by 0011) |
| [0011](0011-supervisor-level-triggered-facts.md) | Supervisor reconciles level-triggered facts instead of an event queue | Accepted (one rule added by 0014; facts source amended by 0018) |
| [0012](0012-watchdog-reset-record-safe-mode.md) | Software watchdog per task, reset record and crash-loop safe mode | Accepted (restart path and classification amended by 0013; defaults boot added by 0022) |
| [0013](0013-restart-mspi-low-speed-and-recovered-restarts.md) | Restarts switch the flash interface to low speed; a watchdog-finished planned restart is planned | Accepted |
| [0014](0014-stale-values-and-library-liveness.md) | Values expire, a hung Modbus worker restarts, MQTT reconnects with the user's settings | Accepted ("not sent" rule amended by 0016) |
| [0015](0015-modbus-health-per-slave.md) | Modbus health per slave, one read in flight per tag | Accepted (write bullet amended by 0021) |
| [0016](0016-hold-last-value-on-temporary-failures.md) | A temporary read failure keeps the last good value | Accepted (write bullet amended by 0021) |
| [0017](0017-wifi-station-state-machine.md) | Wi-Fi station as a tested state machine | Accepted |
| [0018](0018-link-facts-from-module-getters.md) | The supervisor reads link facts from the modules; events only wake it | Accepted |
| [0019](0019-old-commands-ignored-after-reconnect.md) | Retained and broker-queued commands are ignored unless a tag opts in | Accepted |
| [0020](0020-per-unit-hotspot-credentials.md) | Per-unit setup hotspot name and password, derived from the chip ID | Accepted |
| [0021](0021-write-results-do-not-touch-tag-values.md) | Write results are logged and never change a tag's read value | Accepted |
| [0022](0022-defaults-boot-after-crashes-in-safe-mode.md) | After repeated crashes in safe mode, boot on built-in defaults | Accepted |
