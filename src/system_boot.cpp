#include "system_boot.h"

#include <string.h>

/* Boot sequencing rules: see include/system_boot.h. Pure logic, host-tested
 * in test/test_system_boot. */

static system_boot_status_t gStatus;
static bool gComplete = false;

const system_boot_status_t* system_get_boot_status(void) { return &gStatus; }

bool system_boot_is_complete(void) { return __atomic_load_n(&gComplete, __ATOMIC_ACQUIRE); }

void system_boot_mark_complete(void) { __atomic_store_n(&gComplete, true, __ATOMIC_RELEASE); }

void system_boot_reset(void) {
  __atomic_store_n(&gComplete, false, __ATOMIC_RELEASE);
  memset(&gStatus, 0, sizeof(gStatus));
}

static void record_fault(const char* name, sys_status_t status, bool skipped) {
  gStatus.degraded = true;
  if (gStatus.faultTotal < UINT8_MAX) gStatus.faultTotal++;
  if (gStatus.faultCount >= SYSTEM_MAX_BOOT_FAULTS) return;

  system_boot_fault_t* f = &gStatus.faults[gStatus.faultCount];
  memset(f, 0, sizeof(*f));
  if (name != NULL) {
    strncpy(f->step, name, sizeof(f->step) - 1);
  }
  f->step[sizeof(f->step) - 1] = '\0';
  f->status = status;
  f->skipped = skipped;
  /* Entry complete before it is counted: readers on other tasks pair this
   * with an acquire load of faultCount. Single writer (setup()). */
  __atomic_thread_fence(__ATOMIC_RELEASE);
  __atomic_store_n(&gStatus.faultCount, (uint8_t)(gStatus.faultCount + 1), __ATOMIC_RELAXED);
}

/* True if dep names an earlier step (index < upTo) of this table that ran OK. */
static bool dependency_met(const char* dep, const boot_step_t* steps, size_t upTo,
                           const bool* ok) {
  size_t limit = upTo < BOOT_MAX_STEPS ? upTo : BOOT_MAX_STEPS;
  for (size_t i = 0; i < limit; i++) {
    if (steps[i].name != NULL && strcmp(steps[i].name, dep) == 0) return ok[i];
  }
  return false; /* unknown or later step: never start on an unresolved dependency */
}

bool system_boot_run(const boot_step_t* steps, size_t count, boot_step_hook_t hook) {
  return system_boot_run_gated(steps, count, hook, NULL);
}

bool system_boot_run_gated(const boot_step_t* steps, size_t count, boot_step_hook_t hook,
                           boot_field_enabled_fn_t fieldEnabled) {
  if (steps == NULL) {
    if (count == 0) return false;
    gStatus.degraded = true;
    gStatus.recoveryFailed = true;
    return true;
  }

  bool ok[BOOT_MAX_STEPS] = {false};
  bool recoveryFailed = false;

  for (size_t i = 0; i < count; i++) {
    const boot_step_t* step = &steps[i];

    // Safe mode: a gated FIELD step is neither run nor a fault. It stays
    // "not OK" (ok[i] false) so anything depending on it is not run either.
    if (step->group == BOOT_GROUP_FIELD && fieldEnabled != NULL && !fieldEnabled()) {
      gStatus.safeMode = true;
      if (gStatus.notRunTotal < UINT8_MAX) gStatus.notRunTotal++;
      continue;
    }

    bool depsMet = true;
    for (size_t d = 0; d < BOOT_MAX_DEPS; d++) {
      const char* dep = step->dependsOn[d];
      if (dep != NULL && !dependency_met(dep, steps, i, ok)) {
        depsMet = false;
        break;
      }
    }

    sys_status_t status;
    bool skipped = false;
    if (!depsMet) {
      status = SYS_ERR_INVALID_STATE;
      skipped = true;
    } else if (step->fn == NULL) {
      status = SYS_ERR_INVALID_PARAM;
    } else {
      status = step->fn();
    }

    if (i < BOOT_MAX_STEPS) ok[i] = (status == SYS_OK);
    if (status != SYS_OK) {
      record_fault(step->name, status, skipped);
      if (step->group == BOOT_GROUP_RECOVERY) {
        recoveryFailed = true;
        gStatus.recoveryFailed = true;
      }
    }

    if (hook != NULL) hook(step, status, skipped);
  }

  return recoveryFailed;
}
