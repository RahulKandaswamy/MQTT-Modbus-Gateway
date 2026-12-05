import { apiGet, apiPost } from './client.js';

// The device restarts about 1.5 s after replying; reload once it is back.
export const RELOAD_AFTER_REBOOT_MS = 5000;

export async function getSystemInfo() {
  return apiGet('/api/system');
}

// Safe mode only: restart for one normal attempt. Same result shape as
// apiPost ({ ok, status, body }): 202 scheduled, 409 not in safe mode,
// 503 a reboot is already pending, 500 the reboot could not be scheduled.
export async function requestNormalBoot() {
  return apiPost('/api/system/normal-boot');
}
