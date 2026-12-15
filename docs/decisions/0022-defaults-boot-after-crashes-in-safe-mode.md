# 0022. After repeated crashes in safe mode, boot on built-in defaults

- **Status:** Accepted
- **Date:** 2026-12-14
- **Related:** Q-012 (answered: option a), ISS-042, ADR 0012 (extends its safe mode), ADR 0007, ADR 0008

## Context

Safe mode (ADR 0012) starts after a crash streak of 3 and skips only the FIELD boot steps.
The RECOVERY steps (config load, Wi-Fi with the configured station, web server, portal) still
run with the configuration files. If one of them crashes because of what is in those files
(a parse crash after a hand edit, a value that crashes the Wi-Fi or web setup), the gateway
restarts at boot rate, the portal is never reachable and only USB recovers it. Units are
installed at customer sites and updated over USB only.

Options were (a) after further crashes in safe mode, ignore the configuration files and boot
on built-in defaults; (b) skip the Wi-Fi station in safe mode, hotspot only; (c) accept it.

## Decision

Option (a), owner, 2026-12-14.

- A crash reset with a crash streak of **5 or more** whose crashed boot ran in safe mode (two
  more crashes after safe mode began) boots in safe mode **on built-in defaults**; a crash in a
  normal boot never leads there, so a crash that only a FIELD step causes keeps safe mode with
  the files: the configuration files are not read or parsed
  at all, the system configuration is the built-in default (no Wi-Fi station, so hotspot only
  and effectively option b as well; portal recovery login `admin` / `admin`), and there are 0
  tags. The files on LittleFS are left untouched.
- The portal shows that the unit runs on defaults because the saved configuration crashed it,
  and `/api/system` reports it. A portal save writes new files (strict save, ADR 0008) and
  restarts; the next boot is a normal attempt with the new files.
- Everything else of ADR 0012 stays: the automatic retry every 60 min, "Restart normally",
  the streak cleared after 10 min of stable normal running.
- Leaving a defaults boot by any non-crash reset except a brownout lowers the crash streak to 3, so a
  configuration that still crashes goes to safe mode with the files first and to defaults on
  the next crash ("two crashes"); a configuration that only crashes a FIELD step stays in safe
  mode with the files.
- On a defaults boot LittleFS is mounted (a save must work) but never formatted, and no
  configuration file (.json, .bak, .tmp) is opened. A save on that boot does not read the
  current main file: it is moved to `<file>.crashed` (one generation, never loaded, recoverable
  over USB only), the older `.bak` is kept; a second save of the same file on that boot works
  like a normal save.
- The streak that decides this must survive the crash loop itself (RTC mirror / NVS rules of
  ADR 0012 extended: every streak step up to 5 is written to NVS; the last boot's mode is kept
  with every write but never causes one, so crash/brownout loops stay within the wear bound).
- The portal remembers the mode its forms were loaded in: forms from a defaults boot always ask
  before saving, forms from another mode than the device runs now cannot be saved.

## Consequences

- A configuration that crashes a recovery step costs about five boots, then the hotspot and
  the portal are reachable with the per-unit hotspot credentials (ADR 0020) and the recovery
  login, and the configuration can be repaired without USB.
- A crash that does not depend on the configuration files (a firmware bug in the web server
  or Wi-Fi itself) is not cured by this; only a firmware update over USB helps then.
- The portal shows built-in defaults on that boot; a save replaces the saved configuration
  with what is on screen (the portal asks first and names the recovery login, which a save
  keeps unless the user sets another), and the defaults contain placeholder MQTT values that a
  strict save accepts.
- The recovery login `admin` / `admin` is reachable on the hotspot while the unit runs on
  defaults; only someone with the unit's hotspot password gets there.
- A crash before the "health record" boot step is still not counted (ISS-042 note).
