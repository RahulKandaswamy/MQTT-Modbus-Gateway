import './styles/variables.css';
import './styles/base.css';
import './styles/layout.css';
import './styles/components.css';

import { renderTopbar, initTopbar } from './components/topbar.js';
import { renderSidebar, initSidebar } from './components/sidebar.js';
import { showToast } from './components/toast.js';
import { registerPage, navigate, setConfigData } from './utils/router.js';
import { validateRequired, validatePages, clearFieldError } from './utils/validation.js';
import { icons } from './utils/icons.js';
import { apiGet, apiPost, describeFailure } from './api/client.js';
import { getSystemInfo, RELOAD_AFTER_REBOOT_MS } from './api/system.js';
import { isRebootPending, isRebootPendingReply, lockActionButtons, markRebootPending } from './utils/reboot.js';
import {
  DEFAULTS_SAVE_CONFIRM, FORMS_STALE_MESSAGE, defaultsNoticeHtml, formsFromDefaults, formsStale,
  modeChangedBannerHtml, observeMode, setLoadedMode,
} from './utils/config-mode.js';

import * as dashboardPage from './pages/dashboard.js';
import * as wifiPage from './pages/wifi.js';
import * as mqttPage from './pages/mqtt.js';
import * as modbusPage from './pages/modbus.js';
import * as tagsPage from './pages/tags.js';
import * as intervalsPage from './pages/intervals.js';
import * as securityPage from './pages/security.js';

const allPages = [dashboardPage, wifiPage, mqttPage, modbusPage, tagsPage, intervalsPage, securityPage];

function init() {
  document.getElementById('topbar').innerHTML = renderTopbar();
  document.getElementById('sidebar').innerHTML = renderSidebar();
  initSidebar();
  initTopbar();
  allPages.forEach(p => registerPage(p.id, p));

  // Render ALL panels (hidden by default, shown by router)
  const content = document.getElementById('page-content');
  // Page-wide "reload before saving" banner (utils/config-mode.js).
  let html = modeChangedBannerHtml();
  allPages.forEach((p, i) => {
    // Settings pages: notice shown only while the forms hold what was loaded
    // on a defaults boot (utils/config-mode.js; the dashboard has its own banner).
    html += `<div class="panel${i === 0 ? ' active' : ''}" id="panel-${p.id}">
      <div class="page-header"><h2>${p.title}</h2><p>${p.description}</p></div>
      ${p.id !== dashboardPage.id ? defaultsNoticeHtml() : ''}
      ${p.render()}
    </div>`;
  });
  content.innerHTML = html;
  document.getElementById('btn-reload-page').addEventListener('click', () => window.location.reload());

  // Initialize all pages
  allPages.forEach(p => { if (p.init) p.init(); });

  // Set action bar button icons
  document.getElementById('btn-save').innerHTML = `${icons.check} Save Configuration`;
  document.getElementById('btn-reboot').innerHTML = `${icons.refresh} Reboot Gateway`;

  // Mobile menu
  document.getElementById('menu-toggle')?.addEventListener('click', () => {
    document.getElementById('sidebar').classList.toggle('open');
  });

  // Delegated password toggle
  document.addEventListener('click', (e) => {
    const toggle = e.target.closest('.pw-toggle');
    if (!toggle) return;
    const input = toggle.closest('.pw-wrap').querySelector('input');
    if (input.type === 'password') { input.type = 'text'; toggle.innerHTML = icons.eyeOff; }
    else { input.type = 'password'; toggle.innerHTML = icons.eyeOpen; }
  });

  // Delegated validation clear: editing a field clears its error (required
  // or a page's own check).
  const clearOnEdit = (e) => {
    if (e.target instanceof Element && e.target.closest('.field')) clearFieldError(e.target);
  };
  document.addEventListener('input', clearOnEdit);
  document.addEventListener('change', clearOnEdit);

  // Save
  document.getElementById('btn-save').addEventListener('click', handleSave);
  // Reboot
  document.getElementById('btn-reboot').addEventListener('click', handleReboot);

  // Default page
  navigate('dashboard');
  // Load config
  loadConfig();
}

async function loadConfig() {
  // The mode the forms are filled in (ISS-042): read just before the config.
  // A restart after this read shows up as a mode change on the next poll.
  let info = null;
  try { info = await getSystemInfo(); } catch (e) { info = null; }
  setLoadedMode(info);
  try {
    const config = await apiGet('/api/config');
    setConfigData(config);
    allPages.forEach(p => { if (p.setData) p.setData(config); });
  } catch (e) {
    showToast('Failed to load device configuration', 'error');
  }
}

// Opens the page that holds a field the user has to fix, keeping the values
// entered (navigate would otherwise refill the form from the loaded config).
function showFieldPage(field) {
  const panel = field && field.closest('.panel');
  if (panel) navigate(panel.id.replace('panel-', ''), { keepValues: true });
}

async function handleSave() {
  const { valid, firstInvalidField } = validateRequired();
  if (!valid) {
    showFieldPage(firstInvalidField);
    showToast('Please complete all required fields', 'warning');
    return;
  }
  // Each page's own checks (e.g. Wi-Fi password length). The device checks
  // again; its 400 reply is shown below.
  const bad = validatePages(allPages);
  if (bad) {
    showFieldPage(bad.field);
    showToast(bad.message, 'warning');
    return;
  }
  // ISS-042: check the device's mode now (not only at the last poll). Forms
  // loaded in another mode than the device runs now are refused; forms filled
  // on a defaults boot ask first. A normal boot asks nothing.
  try {
    observeMode(await getSystemInfo());
  } catch (e) {
    showToast('Connection error', 'error');
    return;
  }
  if (formsStale()) {
    showToast(FORMS_STALE_MESSAGE, 'error');
    return;
  }
  if (formsFromDefaults() && !confirm(DEFAULTS_SAVE_CONFIRM)) return;
  const config = {};
  allPages.forEach(p => { if (p.getData) Object.assign(config, p.getData()); });

  const btnSave = document.getElementById('btn-save');
  const unlock = lockActionButtons();  // save, reboot and normal-boot
  btnSave.innerHTML = `<svg fill="none" viewBox="0 0 24 24" stroke="currentColor" stroke-width="2" style="animation:spin 1s linear infinite"><path stroke-linecap="round" stroke-linejoin="round" d="M4 4v5h.582m15.356 2A8.001 8.001 0 004.582 9m0 0H9m11 11v-5h-.581m0 0a8.003 8.003 0 01-15.357-2m15.357 2H15"/></svg> Saving...`;

  try {
    const res = await apiPost('/api/config', config);
    if (res.status === 200) {
      // Saved. The device reboots unless it says it could not schedule that.
      if (res.body && res.body.rebooting === false) {
        showToast(res.body.message || 'Saved. Reboot the device to apply.', 'warning');
        resetSaveBtn(unlock);
      } else {
        markRebootPending();
        showToast('Configuration saved \u2014 gateway rebooting', 'success');
        btnSave.textContent = 'Rebooting...';
        setTimeout(() => window.location.reload(), RELOAD_AFTER_REBOOT_MS);
      }
    } else if (isRebootPendingReply(res)) {
      // 503: a reboot is already running (another tab, normal boot). Nothing
      // was saved; no reload here, so the values entered stay visible.
      markRebootPending();
      showToast('Not saved: the gateway is rebooting. Reload the page when it is back and save again.',
        'error');
      btnSave.textContent = 'Rebooting...';
    } else {
      // 400 rejected (with the reasons), 409 busy, 413 too large,
      // 500 storage failure, 503 out of memory / not ready: nothing changed.
      const { message, details } = describeFailure(res, 'Save failed');
      showToast(message, 'error', details);
      resetSaveBtn(unlock);
    }
  } catch (e) {
    showToast('Connection error', 'error');
    resetSaveBtn(unlock);
  }
}

// After a failed request: re-enables the buttons that request disabled
// (`unlock` from lockActionButtons) and restores the labels; nothing while a
// reboot is pending.
function resetSaveBtn(unlock) {
  unlock();
  if (isRebootPending()) return;
  document.getElementById('btn-save').innerHTML = `${icons.check} Save Configuration`;
  document.getElementById('btn-reboot').innerHTML = `${icons.refresh} Reboot Gateway`;
}

async function handleReboot() {
  if (!confirm('Reboot the gateway? Active connections will be dropped.')) return;
  const btnReboot = document.getElementById('btn-reboot');
  const unlock = lockActionButtons();  // save, reboot and normal-boot
  btnReboot.textContent = 'Rebooting...';
  try {
    const res = await apiPost('/api/reboot');
    if (res.ok) {
      markRebootPending();
      showToast('Reboot command dispatched', 'success');
      setTimeout(() => window.location.reload(), RELOAD_AFTER_REBOOT_MS);
    } else if (isRebootPendingReply(res)) {
      markRebootPending();  // 503: one is already running
      showToast('The gateway is already rebooting', 'warning');
      setTimeout(() => window.location.reload(), RELOAD_AFTER_REBOOT_MS);
    } else {
      const { message, details } = describeFailure(res, 'Reboot failed');
      showToast(message, 'error', details);
      resetSaveBtn(unlock);
    }
  } catch (e) {
    showToast('Connection error', 'error');
    resetSaveBtn(unlock);
  }
}

document.addEventListener('DOMContentLoaded', init);
