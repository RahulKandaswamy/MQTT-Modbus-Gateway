// Defaults boot (ISS-042, ADR 0022): after repeated crashes in safe mode the
// gateway runs on built-in defaults and has not read the saved configuration
// files. /api/system reports it in health.safeMode.configDefaults.
//
// Two different things are tracked here:
// - the mode the forms were filled in (loadedMode, set once by main.js
//   loadConfig() from an /api/system reply read just before /api/config):
//   decides the settings-page notice and the save confirmation, because the
//   forms keep what was loaded even if the device restarts meanwhile;
// - the device's current mode (every /api/system poll: topbar, dashboard).
// If a poll shows another mode than the forms were filled in (the hourly retry,
// "Restart normally", a power cycle, a fall back to defaults), the forms are
// stale: a notice asks to reload and Save is refused until the page is
// reloaded. The forms are not refilled automatically (it would discard edits).
// A restart between that /api/system read and /api/config is caught the same
// way: the next poll differs from the recorded mode.

import { isRebootPending } from './reboot.js';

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

const MODE_UNKNOWN = 'unknown';
let loadedMode = null;     // null: forms not filled yet; true/false; MODE_UNKNOWN
let currentDefaults = null; // last poll: null before the first reply
let stale = false;          // sticky until the page is reloaded

// main.js loadConfig(): info is the /api/system reply read just before
// /api/config, or null if that request failed (the mode is then unknown and
// Save is refused until a reload).
export function setLoadedMode(info) {
  loadedMode = info ? isConfigDefaults(info) : MODE_UNKNOWN;
  if (loadedMode === MODE_UNKNOWN) stale = true;
  if (info) currentDefaults = loadedMode;
  updateModeUi();
}

// Every /api/system poll. A reply while a reboot is pending is ignored for the
// stale check (the page reloads by itself then).
export function observeMode(info) {
  currentDefaults = isConfigDefaults(info);
  if (typeof loadedMode === 'boolean' && currentDefaults !== loadedMode && !isRebootPending()) {
    stale = true;
  }
  updateModeUi();
}

// The device runs on defaults now (last poll).
export function isDefaultsBoot() {
  return currentDefaults === true;
}

// The forms were filled on a defaults boot (or the mode is unknown).
export function formsFromDefaults() {
  return loadedMode === true || loadedMode === MODE_UNKNOWN;
}

export function formsStale() {
  return stale;
}

export const FORMS_STALE_MESSAGE =
  'Not saved: the gateway restarted in another mode since this page was loaded. Reload the page first.';

function staleText() {
  return loadedMode === MODE_UNKNOWN
    ? 'The gateway mode could not be read when the settings were loaded, so they may not be ' +
      'what the gateway uses. Reload the page before saving.'
    : 'The gateway restarted in another mode since this page was loaded: the settings shown ' +
      'here are not what it uses now. Reload the page before saving.';
}

function updateModeUi() {
  // Notice on the settings pages: what the forms contain, not the current mode.
  document.body.classList.toggle('config-defaults', loadedMode === true);
  const banner = document.getElementById('mode-changed-banner');
  const show = stale && !isRebootPending();
  if (banner) {
    banner.hidden = !show;
    const t = document.getElementById('mode-changed-text');
    if (t && show) t.textContent = staleText();
  }
  if (show) {
    const save = document.getElementById('btn-save');
    if (save) save.disabled = true;
  }
}

// Confirmation texts for saves that replace the saved files on a defaults boot.
export const DEFAULTS_SAVE_CONFIRM =
  'These settings were loaded while the gateway ran on built-in defaults. Saving replaces your ' +
  'saved configuration with the values on these pages, including the portal login: the Security ' +
  'page holds the recovery login admin/admin, and it stays the login unless you set your own. ' +
  'Check the Wi-Fi, MQTT, Modbus and Security settings first. The gateway restarts right after ' +
  'the save. Continue?';
export const DEFAULTS_UPLOAD_CONFIRM =
  'The gateway runs on built-in defaults. Uploading replaces your saved tag file with this file ' +
  'and restarts the gateway right away; it then tries the saved files again. If you are not sure ' +
  'which file crashed it, save the settings first. Continue?';

// Markup of the one-line notice placed under each settings page header.
export function defaultsNoticeHtml() {
  return `<div class="defaults-notice" role="status">${DEFAULTS_NOTICE_TEXT}</div>`;
}

// Markup of the page-wide "reload before saving" banner (above every panel).
export function modeChangedBannerHtml() {
  return `<div class="safe-mode-banner" id="mode-changed-banner" role="alert" hidden>
    <div class="safe-mode-text">
      <strong>Reload the page before saving</strong>
      <p id="mode-changed-text"></p>
    </div>
    <button class="btn btn-primary" id="btn-reload-page" type="button">Reload page</button>
  </div>`;
}
