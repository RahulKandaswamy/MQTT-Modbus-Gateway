import { icons } from '../utils/icons.js';

let toastTimer = null;

// Shows a toast. `message` and every entry of `details` are rendered as
// text only (textContent), so device text is safe here. Toasts with details
// stay longer.
export function showToast(message, type = 'success', details = []) {
  const el = document.getElementById('toast');
  const iconMap = {
    success: icons.check,
    error: icons.alertCircle,
    warning: icons.alertTriangle
  };
  el.replaceChildren();

  const icon = iconMap[type];
  if (icon) {
    const iconEl = document.createElement('span');
    iconEl.className = 'toast-icon';
    iconEl.innerHTML = icon; // constant SVG markup from icons.js, never device text
    el.appendChild(iconEl);
  }

  const body = document.createElement('div');
  body.className = 'toast-body';
  const text = document.createElement('div');
  text.textContent = String(message);
  body.appendChild(text);
  const list = Array.isArray(details) ? details : [];
  if (list.length) {
    const ul = document.createElement('ul');
    list.forEach((d) => {
      const li = document.createElement('li');
      li.textContent = String(d);
      ul.appendChild(li);
    });
    body.appendChild(ul);
  }
  el.appendChild(body);

  el.className = `toast ${type} show`;
  clearTimeout(toastTimer);
  toastTimer = setTimeout(() => el.classList.remove('show'), list.length ? 12000 : 3500);
}
