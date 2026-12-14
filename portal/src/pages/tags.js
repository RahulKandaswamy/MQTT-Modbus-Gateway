import { icons } from '../utils/icons.js';
import { sectionCard } from '../components/form.js';
import { showToast } from '../components/toast.js';
import { apiUpload, describeFailure } from '../api/client.js';
import { getSystemInfo } from '../api/system.js';
import { DEFAULTS_UPLOAD_CONFIRM, isDefaultsBoot, observeMode } from '../utils/config-mode.js';

// Firmware limit for tag_config.json (CONFIG_TAGS_MAX_BYTES).
const TAGS_MAX_BYTES = 256 * 1024;
// The device restarts about 1.5 s after replying; reload once it is back.
const RELOAD_AFTER_REBOOT_MS = 5000;

export const id = 'tags';
export const title = 'Tag Registry';
export const description = 'Upload the tag configuration file defining Modbus register mappings.';
export const showActions = false;

let selectedFile = null;

export function render() {
  return sectionCard(icons.upload, 'File Upload', `
    <div class="upload-area" id="upload-zone">
      ${icons.cloudUpload}
      <div class="upload-label">Drag and drop <strong>tag_config.json</strong> here, or click to browse</div>
      <div class="selected-file" id="file-name"></div>
      <input type="file" id="file-input" accept=".json">
    </div>
    <div style="margin-top:12px">
      <button class="btn btn-outline" id="btn-upload-tags">${icons.upload} Upload Tag Registry</button>
    </div>
  `);
}

export function init() {
  const zone = document.getElementById('upload-zone');
  const input = document.getElementById('file-input');
  const nameEl = document.getElementById('file-name');

  zone.addEventListener('click', () => input.click());
  zone.addEventListener('dragover', e => { e.preventDefault(); zone.classList.add('dragover'); });
  zone.addEventListener('dragleave', () => zone.classList.remove('dragover'));
  zone.addEventListener('drop', e => {
    e.preventDefault(); zone.classList.remove('dragover');
    if (e.dataTransfer.files.length) {
      selectedFile = e.dataTransfer.files[0];
      nameEl.textContent = selectedFile.name;
      nameEl.style.display = 'block';
    }
  });
  input.addEventListener('change', () => {
    if (input.files.length) {
      selectedFile = input.files[0];
      nameEl.textContent = selectedFile.name;
      nameEl.style.display = 'block';
    }
  });

  document.getElementById('btn-upload-tags').addEventListener('click', async () => {
    if (!selectedFile) { showToast('Select a tag_config.json file first', 'warning'); return; }
    if (selectedFile.size > TAGS_MAX_BYTES) {
      showToast(`File too large (max ${TAGS_MAX_BYTES} bytes)`, 'error');
      return;
    }
    // Defaults boot (ISS-042): the upload replaces the saved tag file. The
    // device's mode is read now, not taken from the last poll.
    try {
      observeMode(await getSystemInfo());
    } catch (e) {
      showToast('Connection error', 'error');
      return;
    }
    if (!confirm(isDefaultsBoot() ? DEFAULTS_UPLOAD_CONFIRM
      : 'Upload this tag registry? The gateway checks it and reboots to apply it.')) return;
    const btn = document.getElementById('btn-upload-tags');
    btn.disabled = true; btn.textContent = 'Uploading...';
    let rebooting = false;
    try {
      // Raw body, not multipart: only the firmware's raw-body path recovers
      // when the connection drops mid-upload (PsychicHttp multipart hangs).
      const res = await apiUpload('/api/upload-tags', selectedFile, (pct) => {
        btn.textContent = `Uploading... ${pct}%`;
      }, 'application/json');
      if (res.status === 200) {
        selectedFile = null; input.value = ''; nameEl.style.display = 'none';
        if (res.body && res.body.rebooting === false) {
          showToast(res.body.message || 'Saved. Reboot the device to apply.', 'warning');
        } else {
          rebooting = true;
          showToast('Tag registry saved — gateway rebooting', 'success');
          btn.textContent = 'Rebooting...';
          setTimeout(() => window.location.reload(), RELOAD_AFTER_REBOOT_MS);
        }
      } else {
        // 400 rejected (with the reasons), 409 busy/expired, 413 too large,
        // 500 storage failure, 503 out of memory / not ready: nothing changed.
        const { message, details } = describeFailure(res, 'Upload failed');
        showToast(message, 'error', details);
      }
    } catch (e) { showToast('Upload connection error', 'error'); }
    finally {
      if (!rebooting) {
        btn.disabled = false;
        btn.innerHTML = `${icons.upload} Upload Tag Registry`;
      }
    }
  });
}

export function setData() {}
export function getData() { return {}; }
