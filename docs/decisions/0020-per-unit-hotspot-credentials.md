# 0020. Per-unit setup hotspot name and password, derived from the chip ID

- **Status:** Accepted
- **Date:** 2026-12-12
- **Related:** Q-009 (answered), ISS-020, ISS-021, ISS-017

## Context

Every gateway opens the same setup hotspot (`Xpredict_Gateway`, one password compiled into
the firmware, `src/wifi_service.cpp`), and the hotspot stays on after the station has joined
the site Wi-Fi. One gateway is installed at every customer site. Whoever learns the hotspot
password at one site can join the gateway at every site, open the portal (default login) and
read the site's Wi-Fi and MQTT passwords (ISS-017) or write to the Modbus slaves. The
password cannot be changed without re-flashing every unit over USB (no OTA).

## Decision

Owner, 2026-12-12.

- **One firmware image for all units; nothing is set by hand per unit.**
- **SSID:** `Xpredict_Gateway_` + the last 4 hex digits of the chip's factory MAC.
- **Password:** derived at boot from the factory MAC and a secret key built into the
  firmware (a keyed hash, cut to a typeable length of at least 12 characters). Same chip,
  same password: after a reflash, an `uploadfs` or a factory reset.
- **The secret key is never in git.** The firmware build reads it from a local file or
  environment variable on the build PC; a release build without it fails. Native tests use
  a fixed test key.
- The SSID and password are printed in the serial log at boot (physical USB access only).
  A script in `scripts/` recomputes the password from a MAC and the key, so a lost label
  never locks a unit out.
- The hotspot stays **always on**, as today. When it is on (only without Wi-Fi config, for
  N minutes after boot, on a button) is a later decision (ISS-021).
- Rejected: a random password generated on first boot and stored in flash (stronger per
  unit, but lost labels need USB to recover, and a full erase changes it).

## Consequences

- A leaked hotspot password affects one unit, not every site.
- Installation step: read the SSID and password from the boot log and put them on a label or
  the installation sheet.
- Anyone with the firmware binary and the derivation can extract the key from a unit and
  compute other units' passwords; accepted for now (no secure boot / flash encryption).
- The build PC must have the key file; it has to be backed up outside the repo, because
  losing it means existing units' passwords can only be read from their serial log.
- A portal field to change the hotspot password per site is possible later; not needed now.
