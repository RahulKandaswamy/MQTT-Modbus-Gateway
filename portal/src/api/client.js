export async function apiGet(url) {
  const res = await fetch(url);
  if (!res.ok) throw new Error(`HTTP ${res.status}`);
  return res.json();
}

// Parses a reply body as JSON; null if it is not JSON (e.g. a library error page).
function parseJson(text) {
  try { return JSON.parse(text); } catch { return null; }
}

// POST with an optional JSON body. Resolves for every HTTP reply with
// { ok, status, body } (body: parsed JSON or null); callers must check `ok`.
// Rejects only when no reply arrived (network error).
export async function apiPost(url, body = null) {
  const options = { method: 'POST' };
  if (body !== null) {
    options.headers = { 'Content-Type': 'application/json' };
    options.body = JSON.stringify(body);
  }
  const res = await fetch(url, options);
  return { ok: res.ok, status: res.status, body: parseJson(await res.text()) };
}

// Upload with progress. `data` is a FormData (multipart) or a File/Blob sent
// as the raw request body with `contentType`. Same result shape as apiPost.
export async function apiUpload(url, data, onProgress, contentType = null) {
  return new Promise((resolve, reject) => {
    const xhr = new XMLHttpRequest();
    xhr.open('POST', url);
    if (contentType) xhr.setRequestHeader('Content-Type', contentType);
    if (onProgress) {
      xhr.upload.addEventListener('progress', (e) => {
        if (e.lengthComputable) onProgress(Math.round((e.loaded / e.total) * 100));
      });
    }
    xhr.onload = () => resolve({
      ok: xhr.status >= 200 && xhr.status < 300,
      status: xhr.status,
      body: parseJson(xhr.responseText)
    });
    xhr.onerror = () => reject(new Error('Upload failed'));
    xhr.send(data);
  });
}

// Toast text for a failed save/upload reply ({ ok, status, body }):
// the device's message, plus its fault list (400 rejections, 500 failures).
// Returns { message, details } where details is an array of plain strings.
export function describeFailure(res, fallback) {
  const body = res && res.body && typeof res.body === 'object' ? res.body : {};
  const message = typeof body.message === 'string' && body.message
    ? body.message
    : `${fallback} (HTTP ${res ? res.status : '?'})`;
  const details = Array.isArray(body.faults) ? body.faults.map(String) : [];
  const total = Number(body.faultTotal) || 0;
  if (total > details.length) details.push(`... and ${total - details.length} more`);
  return { message, details };
}
