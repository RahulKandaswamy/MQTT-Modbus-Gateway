import { icons } from '../utils/icons.js';
import { textField, passwordField, numberField, toggleRow, sectionCard } from '../components/form.js';
import { utf8Length } from '../utils/validation.js';

export const id = 'wifi';
export const title = 'Wi-Fi Station Configuration';
export const description = 'Configure the wireless network credentials for upstream connectivity.';

// Firmware rules (src/config_parse.cpp, ISS-044), counted in UTF-8 bytes:
// SSID 1..32 bytes; password empty (open network) or 8..64 bytes (8..63 is a
// WPA2 passphrase, 64 a hex key); reconnect timeout 1000..4294967295 ms.
const SSID_MAX_BYTES = 32;
const PASSWORD_MIN_BYTES = 8;
const PASSWORD_MAX_BYTES = 64;
const RECONNECT_MIN_MS = 1000;
const RECONNECT_MAX_MS = 4294967295;

export function render() {
  return sectionCard(icons.gear, 'Connection Parameters', `
    <div class="field-grid">
      ${textField({ id: 'wifi-ssid', label: 'Network SSID', placeholder: 'Enter network name', required: true })}
      ${passwordField({ id: 'wifi-password', label: 'WPA2 Password', placeholder: 'Empty for an open network',
        hint: 'Leave empty for an open network, otherwise 8-64 characters.' })}
      ${numberField({ id: 'wifi-reconnectTimeoutMs', label: 'Reconnect Timeout (ms)', placeholder: '20000', required: true,
        min: RECONNECT_MIN_MS, max: RECONNECT_MAX_MS, step: 1 })}
    </div>
    <div class="options-group">
      ${toggleRow({ id: 'wifi-autoReconnect', name: 'Auto Reconnect', description: 'Automatically reconnect when the link drops', checked: true })}
    </div>
  `);
}

export function init() {}

export function setData(config) {
  if (!config.wifi) return;
  const w = config.wifi;
  const el = (id) => document.getElementById(id);
  // Test for presence, not truthiness: "" is a valid (open network) password.
  if (typeof w.ssid === 'string') el('wifi-ssid').value = w.ssid;
  if (typeof w.password === 'string') el('wifi-password').value = w.password;
  if (w.reconnectTimeoutMs !== undefined && w.reconnectTimeoutMs !== null) {
    el('wifi-reconnectTimeoutMs').value = w.reconnectTimeoutMs;
  }
  el('wifi-autoReconnect').checked = w.autoReconnect !== false;
}

// Runs before getData() on save (main.js). The required check (empty SSID or
// timeout) has run already. Returns null or { field, message }.
export function validate() {
  const el = (id) => document.getElementById(id);

  const ssid = el('wifi-ssid');
  if (ssid && utf8Length(ssid.value) > SSID_MAX_BYTES) {
    return { field: ssid, message: `Network SSID: at most ${SSID_MAX_BYTES} bytes` };
  }

  const pw = el('wifi-password');
  if (pw) {
    const n = utf8Length(pw.value);
    if (n > 0 && (n < PASSWORD_MIN_BYTES || n > PASSWORD_MAX_BYTES)) {
      return {
        field: pw,
        message: `Wi-Fi password: leave empty for an open network, or use ${PASSWORD_MIN_BYTES}-` +
          `${PASSWORD_MAX_BYTES} characters (now ${n}; non-ASCII characters count 2-4)`
      };
    }
  }

  const rt = el('wifi-reconnectTimeoutMs');
  if (rt) {
    const v = Number(rt.value);
    if (rt.value.trim() === '' || !Number.isInteger(v) || v < RECONNECT_MIN_MS || v > RECONNECT_MAX_MS) {
      return {
        field: rt,
        message: `Reconnect Timeout: a whole number of milliseconds from ${RECONNECT_MIN_MS} ` +
          `to ${RECONNECT_MAX_MS}`
      };
    }
  }
  return null;
}

export function getData() {
  const el = (id) => document.getElementById(id);
  return {
    wifi: {
      // Sent as typed: the firmware does not trim the SSID, and spaces at
      // either end are part of a WPA passphrase.
      ssid: el('wifi-ssid')?.value ?? '',
      password: el('wifi-password')?.value ?? '',
      autoReconnect: el('wifi-autoReconnect')?.checked ?? true,
      reconnectTimeoutMs: Number(el('wifi-reconnectTimeoutMs')?.value)  // checked by validate()
    }
  };
}
