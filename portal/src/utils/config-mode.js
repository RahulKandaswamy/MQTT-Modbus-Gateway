// Defaults boot (ISS-042, ADR 0022): after repeated crashes the gateway runs
// on built-in defaults and has not read the saved configuration files. The
// settings pages then show defaults, not the saved values, and a save
// replaces the saved files. /api/system reports it in
// health.safeMode.configDefaults; every poll of /api/system (topbar, dashboard)
// passes its reply here, and a body class shows the notice on the settings
// pages (CSS: body.config-defaults .defaults-notice).

export const DEFAULTS_NOTICE_TEXT = 'Showing built-in defaults, not your saved values';

// health.safeMode of an /api/system reply, or null (older firmware, no health).
export function safeModeOf(info) {
  const health = info && info.health && typeof info.health === 'object' ? info.health : null;
  return health && health.safeMode && typeof health.safeMode === 'object' ? health.safeMode : null;
}

export function isConfigDefaults(info) {
  const sm = safeModeOf(info);
  return !!sm && sm.configDefaults === true;
}

// Last state seen by applyConfigMode (false until the first /api/system reply).
let defaultsBoot = false;

export function applyConfigMode(info) {
  defaultsBoot = isConfigDefaults(info);
  document.body.classList.toggle('config-defaults', defaultsBoot);
}

export function isDefaultsBoot() {
  return defaultsBoot;
}

// Confirmation texts for saves that replace the saved files on a defaults boot.
export const DEFAULTS_SAVE_CONFIRM =
  'The gateway runs on built-in defaults. Saving replaces your saved configuration with the ' +
  'values on these pages (check the Wi-Fi, MQTT and Modbus settings first). Continue?';
export const DEFAULTS_UPLOAD_CONFIRM =
  'The gateway runs on built-in defaults. Uploading replaces your saved tag file with this file; ' +
  'the gateway then reboots and tries the saved configuration again. Continue?';

// Markup of the one-line notice placed under each settings page header.
export function defaultsNoticeHtml() {
  return `<div class="defaults-notice" role="status">${DEFAULTS_NOTICE_TEXT}</div>`;
}
