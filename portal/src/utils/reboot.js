// Page-wide reboot state (ISS-005). Once the device has accepted a reboot, or
// answered that one is already pending, the buttons that save or restart stay
// disabled until the page reloads: the device would refuse them (503).

const ACTION_BUTTON_IDS = ['btn-save', 'btn-reboot', 'btn-normal-boot'];

let pending = false;

export function isRebootPending() {
  return pending;
}

// Disables every save / restart button for good (until the page reloads).
export function markRebootPending() {
  pending = true;
  ACTION_BUTTON_IDS.forEach((id) => {
    const b = document.getElementById(id);
    if (b) b.disabled = true;
  });
}

// The device's reply when a reboot is already scheduled
// (web_config_api_reboot_gate): 503 "Device is rebooting". A 503 for another
// reason (out of memory) has a different message.
export function isRebootPendingReply(res) {
  return !!res && res.status === 503 && !!res.body && typeof res.body === 'object' &&
    res.body.message === 'Device is rebooting';
}

// Disables the save / restart buttons that are enabled now, for the duration
// of one request. Returns a function that re-enables only those, and none of
// them once a reboot is pending.
export function lockActionButtons() {
  const locked = ACTION_BUTTON_IDS
    .map((id) => document.getElementById(id))
    .filter((b) => b && !b.disabled);
  locked.forEach((b) => { b.disabled = true; });
  return () => {
    if (pending) return;
    locked.forEach((b) => { b.disabled = false; });
  };
}
