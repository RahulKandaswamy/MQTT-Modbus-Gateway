#ifndef SYSTEM_BOOT_H
#define SYSTEM_BOOT_H

/**
 * @file system_boot.h
 * @brief Host-testable boot sequencing and the boot status read by the portal.
 *
 * No Arduino / FreeRTOS dependencies. main.cpp builds a table of boot steps and
 * hands it to system_boot_run(); the runner decides what runs, what is skipped
 * and what is recorded. main.cpp only does the I/O (logging, restart).
 *
 * Rules:
 *  - Every step runs, in table order. A failing step never stops later steps.
 *  - A step whose function returns anything but SYS_OK is a failure: it is
 *    recorded (name + status) and the boot status becomes degraded.
 *  - A step may list up to BOOT_MAX_DEPS earlier steps (by name) it depends on.
 *    If any of them failed or was skipped, or is not an earlier step of the
 *    same table, the step is not called; it is recorded as skipped with status
 *    SYS_ERR_INVALID_STATE. Dependencies can only be resolved for the first
 *    BOOT_MAX_STEPS steps of a table: naming a step at index >= BOOT_MAX_STEPS
 *    counts as unresolved, so the dependent is skipped.
 *  - Names should be unique. If several earlier steps share the dependency's
 *    name, the first one (lowest index) decides.
 *  - A failed or skipped BOOT_GROUP_RECOVERY step sets recoveryFailed.
 *  - A step with fn == NULL is a failure with SYS_ERR_INVALID_PARAM.
 *  - Field gate (system_boot_run_gated, safe mode ISS-005): when it returns
 *    false at a BOOT_GROUP_FIELD step, that step is not run and NOT recorded
 *    as a fault (the fault list stays meaningful); safeMode is set and
 *    notRunTotal counted instead, the hook is not called, and the step counts
 *    as not OK for its dependents (which are FIELD steps too, so also not
 *    run). RECOVERY steps are never gated. The gate is evaluated at each FIELD
 *    step, so an earlier RECOVERY step can decide it.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "system_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------- boot status */

#define SYSTEM_MAX_BOOT_FAULTS 8
#define SYSTEM_BOOT_STEP_NAME_LEN 24

typedef struct {
  char step[SYSTEM_BOOT_STEP_NAME_LEN]; /* step name, truncated, NUL-terminated */
  sys_status_t status;                  /* returned status, or SYS_ERR_INVALID_STATE if skipped */
  bool skipped;                         /* not run because a dependency failed */
} system_boot_fault_t;

typedef struct {
  bool degraded;          /* any step failed or was skipped */
  bool recoveryFailed;    /* a RECOVERY-group step failed or was skipped */
  uint8_t faultCount;     /* stored, <= SYSTEM_MAX_BOOT_FAULTS */
  uint8_t faultTotal;     /* all, saturating at 255 */
  system_boot_fault_t faults[SYSTEM_MAX_BOOT_FAULTS]; /* first faultCount entries, in boot order */
  bool safeMode;          /* only records that the runner's field gate kept FIELD
                             steps from running (ISS-005). The authoritative safe-mode
                             state (decision, reason, retry) is the health snapshot
                             (system_health_get(), system_health.h); /api/system
                             reports that, not this flag. */
  uint8_t notRunTotal;    /* FIELD steps not run because of the gate, saturating at 255 */
} system_boot_status_t;

/* Boot status of this run. Never NULL; the pointer stays valid forever.
 * Written only by system_boot_run() from setup(); read-only for everyone else.
 *
 * Reading from another task (e.g. the httpd task) while boot may still run:
 *  - If system_boot_is_complete() returns true (acquire load), the whole
 *    status is final and can be read without further synchronisation.
 *  - Otherwise it may still grow. A fault entry is fully written, then a
 *    release fence, then faultCount is incremented; read the count with
 *    __atomic_load_n(&s->faultCount, __ATOMIC_ACQUIRE) and only use entries
 *    below it. The flags and faultTotal may be ahead of the stored list. */
const system_boot_status_t* system_get_boot_status(void);

/* True once system_boot_mark_complete() was called (acquire load). */
bool system_boot_is_complete(void);

/* Called by setup() after the whole table and the boot summary have run
 * (release store). The status must not be written afterwards, except
 * through system_boot_reset(). */
void system_boot_mark_complete(void);

/* ------------------------------------------------------------------ runner */

#define BOOT_MAX_DEPS 2
#define BOOT_MAX_STEPS 32

typedef sys_status_t (*boot_step_fn_t)(void);

typedef enum { BOOT_GROUP_RECOVERY = 0, BOOT_GROUP_FIELD = 1 } boot_group_t;

typedef struct {
  const char* name;                     /* unique within the table */
  boot_group_t group;
  boot_step_fn_t fn;
  const char* dependsOn[BOOT_MAX_DEPS]; /* names of earlier steps, NULL = none */
} boot_step_t;

/* Called after every step (OK, failed or skipped), before the next one runs.
 * status is SYS_OK for a successful step. */
typedef void (*boot_step_hook_t)(const boot_step_t* step, sys_status_t status, bool skipped);

/* Clears the boot status (not degraded, no faults, not complete). */
void system_boot_reset(void);

/* Runs count steps in order following the rules above and records the results
 * in the boot status (added to what is already there; call
 * system_boot_reset() first for a fresh status). hook may be NULL.
 * Returns true if a RECOVERY-group step failed or was skipped in this call.
 * steps == NULL with count > 0 runs nothing, marks the status degraded and
 * recoveryFailed (no fault entry) and returns true. */
bool system_boot_run(const boot_step_t* steps, size_t count, boot_step_hook_t hook);

/* Field gate: true = FIELD steps may run. Called once per FIELD step, from
 * system_boot_run_gated() (setup() context). */
typedef bool (*boot_field_enabled_fn_t)(void);

/* system_boot_run() with a field gate (rules above). fieldEnabled NULL = every
 * FIELD step enabled (same as system_boot_run()). */
bool system_boot_run_gated(const boot_step_t* steps, size_t count, boot_step_hook_t hook,
                           boot_field_enabled_fn_t fieldEnabled);

#ifdef __cplusplus
}
#endif

#endif
