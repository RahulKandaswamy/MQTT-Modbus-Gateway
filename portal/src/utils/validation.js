// Client-side checks before a save. The firmware stays the authority: it
// validates again and its 400 reply (with the reasons) is shown as before.

export function validateRequired() {
  clearErrors();
  let valid = true;
  let firstInvalidField = null;
  document.querySelectorAll('[data-required]').forEach(field => {
    if (field.value.trim() === '') {
      markInvalid(field);
      valid = false;
      if (!firstInvalidField) firstInvalidField = field;
    }
  });
  return { valid, firstInvalidField };
}

// Clears every field error (only form fields: toasts also use .error).
export function clearErrors() {
  document.querySelectorAll('.field .error, .field.error').forEach(el => el.classList.remove('error'));
  document.querySelectorAll('.field .error-msg[data-default-msg]').forEach(m => {
    m.textContent = m.dataset.defaultMsg;
  });
}

// Marks one input invalid. message (optional, plain text, set with
// textContent) replaces the field's "... is required" text until the field is
// edited or the next save.
export function markInvalid(input, message) {
  input.classList.add('error');
  const field = input.closest('.field');
  if (!field) return;
  field.classList.add('error');
  const msg = field.querySelector('.error-msg');
  if (msg && message) {
    if (msg.dataset.defaultMsg === undefined) msg.dataset.defaultMsg = msg.textContent;
    msg.textContent = message;
  }
}

// Clears the error of the field that holds input (on edit).
export function clearFieldError(input) {
  const field = input.closest('.field');
  if (!field) return;
  input.classList.remove('error');
  field.classList.remove('error');
  const msg = field.querySelector('.error-msg[data-default-msg]');
  if (msg) msg.textContent = msg.dataset.defaultMsg;
}

// Runs validate() of every page that has one, in order. A page's validate()
// returns null when its fields are fine, or { field, message } for the first
// bad one. The first failure is marked and returned; null when all pass.
export function validatePages(pages) {
  for (const page of pages) {
    if (typeof page.validate !== 'function') continue;
    const bad = page.validate();
    if (bad && bad.field) {
      markInvalid(bad.field, bad.message);
      return bad;
    }
  }
  return null;
}

// Length in UTF-8 bytes, as the firmware counts strings (strlen).
export function utf8Length(s) {
  return new TextEncoder().encode(String(s)).length;
}
