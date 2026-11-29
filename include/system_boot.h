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
 *    BOOT_MAX_STEPS steps of a table.
 *  - A failed or skipped BOOT_GROUP_RECOVERY step sets recoveryFailed.
 *  - A step with fn == NULL is a failure with SYS_ERR_INVALID_PARAM.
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
} system_boot_status_t;

/* Boot status of this run. Never NULL; the pointer stays valid forever.
 * Written only by system_boot_run() (from setup()); a fault entry is complete
 * before faultCount covers it. Read-only for everyone else. */
const system_boot_status_t* system_get_boot_status(void);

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

/* Clears the boot status (not degraded, no faults). */
void system_boot_reset(void);

/* Runs count steps in order following the rules above and records the results
 * in the boot status (added to what is already there; call
 * system_boot_reset() first for a fresh status). hook may be NULL.
 * Returns true if a RECOVERY-group step failed or was skipped in this call.
 * steps == NULL with count > 0 runs nothing, marks the status degraded and
 * recoveryFailed (no fault entry) and returns true. */
bool system_boot_run(const boot_step_t* steps, size_t count, boot_step_hook_t hook);

#ifdef __cplusplus
}
#endif

#endif
