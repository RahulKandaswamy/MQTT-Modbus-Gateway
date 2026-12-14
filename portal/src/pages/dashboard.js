import { icons } from '../utils/icons.js';
import { getSystemInfo, requestNormalBoot, RELOAD_AFTER_REBOOT_MS } from '../api/system.js';
import { describeFailure } from '../api/client.js';
import { showToast } from '../components/toast.js';
import { isRebootPending, isRebootPendingReply, lockActionButtons, markRebootPending } from '../utils/reboot.js';
import { isConfigDefaults, observeMode, safeModeOf } from '../utils/config-mode.js';

export const id = 'dashboard';
export const title = 'System Dashboard';
export const description = 'Real-time system health and resource utilization.';
export const showActions = false;

let refreshTimer = null;

export function render() {
  return `
    <!-- ── Built-in defaults (ISS-042, ADR 0022, filled by updateDefaultsBanner) ── -->
    <div class="safe-mode-banner" id="defaults-banner" role="alert" hidden>
      <div class="safe-mode-text">
        <strong>Running on built-in defaults</strong>
        <p id="defaults-cause"></p>
        <p>The settings pages show defaults, not your saved values. Each save and each tag upload replaces that saved file and restarts the gateway right away, which then tries the saved files again; a replaced file is kept as &lt;file&gt;.crashed (recoverable over USB only).</p>
        <p>If you are not sure which file crashed it, fix the settings first: Wi-Fi, MQTT, Modbus, and your own portal login on the Security page (otherwise admin/admin stays the login). Save, then upload the tag file.</p>
      </div>
    </div>

    <!-- ── First boot after a defaults boot (filled by updateDefaultsBanner) ── -->
    <div class="info-banner" id="streak-lowered-banner" role="status" hidden>
      Trying the saved configuration again after a defaults boot.
    </div>

    <!-- ── Safe mode (ISS-005, filled by updateSafeModeBanner) ── -->
    <div class="safe-mode-banner" id="safe-mode-banner" role="alert" hidden>
      <div class="safe-mode-text">
        <strong>Safe mode: field services stopped</strong>
        <p>Modbus polling and MQTT are not running after repeated crashes. Wi-Fi, the hotspot and this portal work so the gateway can be checked and fixed.</p>
        <p id="safe-mode-reason"></p>
        <p id="safe-mode-retry"></p>
      </div>
      <button class="btn btn-primary" id="btn-normal-boot" type="button">Restart normally</button>
    </div>

    <!-- ── Config / boot faults (filled by updateFaultBanner) ── -->
    <div class="fault-banner" id="fault-banner" role="alert" hidden></div>

    <!-- ── System Overview ── -->
    <div class="dashboard-section">
      <div class="dashboard-section-header">
        <div class="dashboard-section-icon">${icons.activity}</div>
        <div class="dashboard-section-title">System Overview</div>
      </div>
      <div class="kpi-grid">
        <div class="kpi-card">
          <div class="kpi-label">Firmware</div>
          <div class="kpi-value sm" id="kpi-fw">--</div>
        </div>
        <div class="kpi-card">
          <div class="kpi-label">Uptime</div>
          <div class="kpi-value" id="kpi-uptime">--</div>
        </div>
        <div class="kpi-card">
          <div class="kpi-label">Free Heap (RAM)</div>
          <div class="kpi-value" id="kpi-heap">--</div>
        </div>
        <div class="kpi-card">
          <div class="kpi-label">Min Free Heap</div>
          <div class="kpi-value" id="kpi-min-heap">--</div>
        </div>
        <div class="kpi-card">
          <div class="kpi-label">CPU Temperature</div>
          <div class="kpi-value" id="kpi-temp">--</div>
        </div>
      </div>
    </div>

    <!-- ── Device Health (ISS-005, filled by updateHealth) ── -->
    <div class="dashboard-section">
      <div class="dashboard-section-header">
        <div class="dashboard-section-icon">${icons.alertTriangle}</div>
        <div class="dashboard-section-title">Device Health</div>
      </div>
      <div class="kpi-grid">
        <div class="kpi-card">
          <div class="kpi-label">Last Reset</div>
          <div class="kpi-value sm" id="kpi-reset">--</div>
          <div class="kpi-sub" id="kpi-reset-sub"></div>
        </div>
        <div class="kpi-card">
          <div class="kpi-label">Boots</div>
          <div class="kpi-value" id="kpi-boots">--</div>
          <div class="kpi-sub" id="kpi-boots-sub"></div>
        </div>
        <div class="kpi-card">
          <div class="kpi-label">Crashes</div>
          <div class="kpi-value" id="kpi-crashes">--</div>
          <div class="kpi-sub" id="kpi-crashes-sub"></div>
        </div>
        <div class="kpi-card">
          <div class="kpi-label">Last Crash</div>
          <div class="kpi-value sm" id="kpi-last-crash">--</div>
          <div class="kpi-sub" id="kpi-last-crash-sub"></div>
        </div>
        <div class="kpi-card">
          <div class="kpi-label">Watchdog</div>
          <div class="kpi-value sm" id="kpi-watchdog">--</div>
          <div class="kpi-sub" id="kpi-watchdog-sub"></div>
        </div>
        <div class="kpi-card" id="kpi-storage-card" hidden>
          <div class="kpi-label">Health Record Storage</div>
          <div class="kpi-value sm" id="kpi-storage">--</div>
          <div class="kpi-sub" id="kpi-storage-sub"></div>
        </div>
      </div>
    </div>

    <!-- ── Flash Storage ── -->
    <div class="dashboard-section">
      <div class="dashboard-section-header">
        <div class="dashboard-section-icon">${icons.hardDrive}</div>
        <div class="dashboard-section-title">Flash Storage (LittleFS)</div>
      </div>
      <div class="kpi-grid">
        <div class="kpi-card">
          <div class="kpi-label">Usage</div>
          <div class="kpi-value sm" id="kpi-flash-text">--</div>
          <div class="kpi-bar-track">
            <div class="kpi-bar-fill" id="kpi-flash-bar" style="width: 0%"></div>
          </div>
        </div>
        <div class="kpi-card">
          <div class="kpi-label">Total Capacity</div>
          <div class="kpi-value" id="kpi-flash-total">--</div>
        </div>
      </div>
    </div>

    <!-- ── Wi-Fi ── -->
    <div class="dashboard-section">
      <div class="dashboard-section-header">
        <div class="dashboard-section-icon">${icons.wifi}</div>
        <div class="dashboard-section-title">Wi-Fi</div>
      </div>
      <div class="kpi-grid">
        <div class="kpi-card">
          <div class="kpi-label">Status</div>
          <div class="kpi-value sm" id="kpi-wifi-status">--</div>
        </div>
        <div class="kpi-card">
          <div class="kpi-label">IP Address</div>
          <div class="kpi-value sm" id="kpi-wifi-ip">--</div>
        </div>
        <div class="kpi-card">
          <div class="kpi-label">Signal (RSSI)</div>
          <div class="kpi-value" id="kpi-wifi-rssi">--</div>
        </div>
      </div>
    </div>

    <!-- ── MQTT Broker ── -->
    <div class="dashboard-section">
      <div class="dashboard-section-header">
        <div class="dashboard-section-icon">${icons.cloud}</div>
        <div class="dashboard-section-title">MQTT Broker</div>
      </div>
      <div class="kpi-grid">
        <div class="kpi-card">
          <div class="kpi-label">Connection</div>
          <div class="kpi-value sm" id="kpi-mqtt-status">--</div>
        </div>
      </div>
    </div>

    <!-- ── Fieldbus ── -->
    <div class="dashboard-section">
      <div class="dashboard-section-header">
        <div class="dashboard-section-icon">${icons.terminal}</div>
        <div class="dashboard-section-title">Fieldbus</div>
      </div>
      <div class="kpi-grid">
        <div class="kpi-card">
          <div class="kpi-label">Active Tags</div>
          <div class="kpi-value" id="kpi-tags">--</div>
        </div>
        <div class="kpi-card">
          <div class="kpi-label">Publisher</div>
          <div class="kpi-value sm" id="kpi-publisher">--</div>
        </div>
      </div>
    </div>
  `;
}

// init() runs at page load (main.js) and again on every visit (router.js
// navigate): the click handler is added once and the poller replaced, never
// stacked (one more 5 s poller per visit would load the single httpd task).
let normalBootListening = false;

export function init() {
  const btn = document.getElementById('btn-normal-boot');
  if (btn && !normalBootListening) {
    btn.addEventListener('click', handleNormalBoot);
    normalBootListening = true;
  }
  if (refreshTimer) clearInterval(refreshTimer);
  fetchSystemInfo();
  refreshTimer = setInterval(fetchSystemInfo, 5000);
}

// Set once "Restart normally" was accepted: the banner keeps the button
// disabled until the page reloads.
let normalBootRequested = false;

async function handleNormalBoot() {
  if (normalBootRequested || isRebootPending()) return;
  if (!confirm('Restart the gateway normally? Modbus polling and MQTT start again. ' +
               'If it crashes again soon after starting, it returns to safe mode.')) return;
  const btn = document.getElementById('btn-normal-boot');
  normalBootRequested = true;
  // Only the buttons enabled now are disabled here and restored on failure
  // (a save in progress keeps its own; none come back once a reboot is pending).
  const unlock = lockActionButtons();
  if (btn) btn.textContent = 'Restarting...';
  try {
    const res = await requestNormalBoot();
    if (res.ok) {
      markRebootPending();
      showToast('Restarting in normal mode', 'success');
      setTimeout(() => window.location.reload(), RELOAD_AFTER_REBOOT_MS);
      return;
    }
    if (isRebootPendingReply(res)) {
      // 503: another reboot (another tab, a save) is already running.
      markRebootPending();
      showToast('The gateway is already rebooting', 'warning');
      setTimeout(() => window.location.reload(), RELOAD_AFTER_REBOOT_MS);
      return;
    }
    // 409 not in safe mode (any more), 500 not scheduled.
    const { message, details } = describeFailure(res, 'Restart failed');
    showToast(message, 'error', details);
  } catch (e) {
    showToast('Connection error', 'error');
  }
  normalBootRequested = false;
  unlock();
  if (btn) btn.textContent = 'Restart normally';
}

async function fetchSystemInfo() {
  try {
    const info = await getSystemInfo();

    observeMode(info);
    updateDefaultsBanner(info);
    updateSafeModeBanner(info);
    updateFaultBanner(info);
    updateHealth(info);

    // ── System Overview ──
    const fwEl = document.getElementById('kpi-fw');
    if (fwEl && info.fwVersion) fwEl.textContent = `v${info.fwVersion}`;

    if (info.uptime !== undefined) {
      document.getElementById('kpi-uptime').textContent = formatUptime(info.uptime);
    }
    if (info.freeHeap !== undefined) {
      document.getElementById('kpi-heap').textContent = `${(info.freeHeap / 1024).toFixed(1)} KB`;
    }
    if (info.minFreeHeap !== undefined) {
      const minEl = document.getElementById('kpi-min-heap');
      const minKB = (info.minFreeHeap / 1024).toFixed(1);
      minEl.textContent = `${minKB} KB`;
      // Warn if min heap drops below 20KB
      minEl.style.color = info.minFreeHeap < 20480 ? 'var(--error)' : 'var(--text-primary)';
    }
    if (info.cpuTemp !== undefined) {
      document.getElementById('kpi-temp').textContent = `${info.cpuTemp.toFixed(1)} °C`;
    }

    // ── Flash Storage ──
    if (info.flashTotal && info.flashUsed !== undefined) {
      const totalKB = (info.flashTotal / 1024).toFixed(0);
      const usedKB = (info.flashUsed / 1024).toFixed(0);
      const percent = Math.round((info.flashUsed / info.flashTotal) * 100);
      document.getElementById('kpi-flash-text').textContent = `${usedKB} / ${totalKB} KB (${percent}%)`;
      document.getElementById('kpi-flash-total').textContent = `${totalKB} KB`;
      document.getElementById('kpi-flash-bar').style.width = `${percent}%`;
      document.getElementById('kpi-flash-bar').style.background =
        percent > 85 ? 'var(--error)' : 'var(--accent)';
    }

    // ── Wi-Fi ──
    const wifiStatusEl = document.getElementById('kpi-wifi-status');
    const wifiIpEl = document.getElementById('kpi-wifi-ip');
    const wifiRssiEl = document.getElementById('kpi-wifi-rssi');

    // Station states 150..154 (include/wifi_fsm.h). wifiStationDisabled
    // (ISS-044): no SSID set, only the hotspot runs; checked first because
    // the state is then IDLE, which would read as "Disconnected".
    if (info.wifiStationDisabled === true) {
      setStatus(wifiStatusEl, 'offline', 'Station off (no SSID set)');
    } else if (info.wifiStateCode !== undefined) {
      const state = info.wifiStateCode;
      if (state === 154) {
        setStatus(wifiStatusEl, 'online', 'Connected');
      } else if (state === 152) {
        setStatus(wifiStatusEl, 'waiting', 'Acquiring IP...');
      } else if (state === 151) {
        setStatus(wifiStatusEl, 'waiting', 'Connecting...');
      } else if (state === 153) {
        setStatus(wifiStatusEl, 'offline', 'Retrying...');
      } else {
        setStatus(wifiStatusEl, 'offline', 'Disconnected');
      }
    }

    wifiIpEl.textContent = info.ipAddress ? String(info.ipAddress) : '0.0.0.0';

    if (info.rssi !== undefined) {
      wifiRssiEl.textContent = `${info.rssi} dBm`;
    } else {
      wifiRssiEl.textContent = '--';
    }

    // ── MQTT ──
    const mqttEl = document.getElementById('kpi-mqtt-status');
    if (info.mqttStatus) {
      mqttEl.innerHTML = '<span class="status-dot online"></span>Online';
    } else {
      mqttEl.innerHTML = '<span class="status-dot offline"></span>Offline';
    }

    // ── Fieldbus ──
    if (info.activeTags !== undefined) {
      document.getElementById('kpi-tags').textContent = info.activeTags;
    }
    const pubEl = document.getElementById('kpi-publisher');
    if (info.publisherStatus) {
      pubEl.innerHTML = '<span class="status-dot online"></span>Running';
    } else {
      pubEl.innerHTML = '<span class="status-dot offline"></span>Stopped';
    }

  } catch (e) {
    console.error('Failed to fetch system info', e);
  }
}

// Defaults-boot banner and the info line after one (ISS-042, ADR 0022).
// Hidden when the firmware sends no `health.safeMode` (older versions).
function updateDefaultsBanner(info) {
  const sm = safeModeOf(info);
  const defaults = isConfigDefaults(info);
  const el = document.getElementById('defaults-banner');
  if (el) {
    el.hidden = !defaults;
    if (defaults) {
      const streak = Number(info.health.crashStreak);
      const streakText = Number.isInteger(streak) && streak > 0 ? ` (crash streak ${streak})` : '';
      setText('defaults-cause',
        `The saved configuration was not loaded after repeated crashes in safe mode${streakText}: ` +
        'the Wi-Fi station is off and the portal login is the recovery login admin/admin.');
    }
  }
  const retryLine = document.getElementById('streak-lowered-banner');
  if (retryLine) retryLine.hidden = defaults || !(sm && sm.streakLowered === true);
}

// Safe-mode banner (ISS-005). Device text only through textContent.
// Hidden when not in safe mode or when the firmware sends no `health`.
function updateSafeModeBanner(info) {
  const el = document.getElementById('safe-mode-banner');
  if (!el) return;
  const sm = safeModeOf(info);
  const active = !!sm && sm.active === true;
  el.hidden = !active;
  if (!active) return;

  const reason = typeof sm.reason === 'string' && sm.reason ? sm.reason : 'repeated crashes';
  document.getElementById('safe-mode-reason').textContent = `Reason: ${reason}`;
  const retryS = Number(sm.retryInS);
  const retryEl = document.getElementById('safe-mode-retry');
  if (Number.isFinite(retryS) && retryS > 0) {
    const min = Math.ceil(retryS / 60);
    retryEl.textContent = `Normal boot retry in ${min} min`;
  } else {
    retryEl.textContent = 'Normal boot retry is due now';
  }
  const btn = document.getElementById('btn-normal-boot');
  if (btn && (normalBootRequested || isRebootPending())) btn.disabled = true;
}

// Sets an element to a status dot (constant markup) followed by text.
function setStatus(el, state, text) {
  if (!el) return;
  const dot = document.createElement('span');
  dot.className = `status-dot ${state}`;
  el.replaceChildren(dot, document.createTextNode(String(text)));
}

function setText(id, text) {
  const el = document.getElementById(id);
  if (el) el.textContent = String(text);
  return el;
}

// Device Health card (ISS-005): reset reason, boot and crash counters, last
// crash, watchdog and health-record storage. Device text only via textContent.
function updateHealth(info) {
  const h = info && info.health && typeof info.health === 'object' ? info.health : null;
  const ids = ['kpi-reset', 'kpi-boots', 'kpi-crashes', 'kpi-last-crash'];
  const subs = ['kpi-reset-sub', 'kpi-boots-sub', 'kpi-crashes-sub', 'kpi-last-crash-sub'];
  if (!h || h.initialized !== true) {
    ids.forEach((id) => setText(id, '--'));
    subs.forEach((id) => setText(id, ''));
  } else {
    const num = (v) => (Number.isFinite(Number(v)) ? Number(v) : 0);

    // Last reset: reason, class and the restart note (what restarted it).
    setText('kpi-reset', String(h.resetReason ?? 'unknown'));
    let resetSub = String(h.resetClass ?? '');
    const note = h.restartNote && typeof h.restartNote === 'object' ? h.restartNote : null;
    if (note && note.cause && note.cause !== 'none') {
      resetSub += ` · ${String(note.cause)}${note.detail ? ` (${String(note.detail)})` : ''}`;
    }
    if (note && num(note.uptimeS) > 0) {
      resetSub += ` · previous run ${formatUptime(num(note.uptimeS))}`;
    }
    setText('kpi-reset-sub', resetSub);

    setText('kpi-boots', num(h.bootCount));
    const brownouts = num(h.brownoutCount);
    setText('kpi-boots-sub', brownouts > 0 ? `${brownouts} brownout${brownouts === 1 ? '' : 's'}` : '');

    const crashes = num(h.crashCount);
    const streak = num(h.crashStreak);
    const crashEl = setText('kpi-crashes', crashes);
    if (crashEl) crashEl.style.color = streak > 0 ? 'var(--warning)' : 'var(--text-primary)';
    setText('kpi-crashes-sub',
      `Streak: ${streak}${h.stable === true ? ' · stable' : ''}`);

    const lc = h.lastCrash && typeof h.lastCrash === 'object' ? h.lastCrash : null;
    if (lc) {
      setText('kpi-last-crash', String(lc.description || lc.reason || 'unknown'));
      const up = num(lc.uptimeS);
      setText('kpi-last-crash-sub',
        `${up > 0 ? `after ${formatUptime(up)}` : 'uptime unknown'} · boot #${num(lc.boot)}`);
    } else {
      setText('kpi-last-crash', 'None');
      setText('kpi-last-crash-sub', '');
    }

    // Storage of the health record: shown only when there is a problem.
    const storageCard = document.getElementById('kpi-storage-card');
    if (storageCard) {
      const bad = h.storageOk === false;
      storageCard.hidden = !bad;
      if (bad) {
        setStatus(document.getElementById('kpi-storage'), 'offline', 'Not saved');
        setText('kpi-storage-sub',
          `NVS error ${String(h.storageErr ?? '?')}: counters may be lost at power-off`);
      }
    }
  }

  // Watchdog: monitor task and hardware task watchdog. IDLE1 joins only after
  // boot, so it counts only once boot is complete.
  const w = info && info.watchdog && typeof info.watchdog === 'object' ? info.watchdog : null;
  const wdEl = document.getElementById('kpi-watchdog');
  if (!w) {
    setText('kpi-watchdog', '--');
    setText('kpi-watchdog-sub', '');
  } else {
    const bootDone = !!(info.boot && info.boot.complete === true);
    const problems = [];
    if (w.running !== true) problems.push('monitor not running');
    if (w.hwWdtOk !== true) problems.push('hardware watchdog not set up');
    if (bootDone && w.idle1Watched !== true) problems.push('core 1 idle not watched');
    setStatus(wdEl, problems.length ? 'offline' : 'online', problems.length ? 'Not OK' : 'OK');
    const parts = problems.length ? problems
      : [`${Number(w.watchCount) || 0} tasks watched`, `HW ${Number(w.hwWdtTimeoutS) || 0} s`];
    const dropped = Number(info.logDropped) || 0;
    if (dropped > 0) parts.push(`${dropped} log lines dropped`);
    setText('kpi-watchdog-sub', parts.join(' · '));
  }
}

// Warning banner for config load faults and failed boot steps.
// Device text is only ever set with textContent. Hidden when everything is OK
// or when the firmware does not send `config` / `boot` (older versions).
function updateFaultBanner(info) {
  const el = document.getElementById('fault-banner');
  if (!el) return;
  const cfg = info && info.config && typeof info.config === 'object' ? info.config : null;
  const boot = info && info.boot && typeof info.boot === 'object' ? info.boot : null;
  const sysBackup = !!cfg && cfg.systemFromBackup === true;
  const tagsBackup = !!cfg && cfg.tagsFromBackup === true;
  const fsFormatted = !!cfg && cfg.fsFormatted === true;
  const cfgBad = !!cfg && (cfg.ok === false || sysBackup || tagsBackup || fsFormatted);
  const bootBad = !!boot && boot.degraded === true;

  el.replaceChildren();
  el.hidden = !(cfgBad || bootBad);
  if (el.hidden) return;

  const add = (parent, tag, text) => {
    const n = document.createElement(tag);
    n.textContent = text;
    parent.appendChild(n);
    return n;
  };
  const addList = (items, total) => {
    const ul = add(el, 'ul', '');
    items.forEach((t) => add(ul, 'li', t));
    if (total > items.length) add(ul, 'li', `... and ${total - items.length} more`);
  };

  if (cfgBad) {
    add(el, 'strong', 'Configuration problems');
    if (fsFormatted) {
      add(el, 'p', 'The filesystem was unreadable and was formatted; configuration was reset to defaults.');
    }
    const skipped = Number(cfg.tagsSkipped) || 0;
    const total = Number(cfg.faultTotal) || 0;
    // One "..., backup used" fault per file loaded from its backup.
    const backupFaults = (sysBackup ? 1 : 0) + (tagsBackup ? 1 : 0);
    if (backupFaults > 0) add(el, 'p', 'Loaded from backup: the saved file was unusable');
    // Every other fault that is not a skipped tag means a default replaced a value.
    if (cfg.system === 'defaults' || cfg.tags === 'defaults' || total > skipped + backupFaults ||
        (skipped === 0 && backupFaults === 0)) {
      add(el, 'p', 'Defaults are in use: check the configuration pages');
    }
    if (skipped > 0) add(el, 'p', 'Some tags were skipped: check the tag file');
    const faults = Array.isArray(cfg.faults) ? cfg.faults.map(String) : [];
    addList(faults, total);
  }

  if (bootBad) {
    add(el, cfgBad ? 'p' : 'strong', 'Some services did not start');
    const steps = Array.isArray(boot.faults) ? boot.faults : [];
    addList(
      steps.map((f) => {
        const s = f || {};
        return `${String(s.step)}: ${s.skipped ? 'skipped, a step it needs failed' : `failed (${String(s.error ?? s.status)})`}`;
      }),
      Number(boot.faultTotal) || 0
    );
  }
}

function formatUptime(seconds) {
  const d = Math.floor(seconds / 86400);
  const h = Math.floor((seconds % 86400) / 3600);
  const m = Math.floor((seconds % 3600) / 60);
  const s = seconds % 60;
  if (d > 0) return `${d}d ${h}h ${m}m`;
  if (h > 0) return `${h}h ${m}m`;
  return `${m}m ${s}s`;
}

export function setData() {}
export function getData() { return {}; }