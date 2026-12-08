#ifndef ACQUISITION_SCHED_H
#define ACQUISITION_SCHED_H

/**
 * @file acquisition_sched.h
 * @brief Host-testable scan scheduling of the acquisition engine (ISS-010).
 *
 * No Arduino / FreeRTOS dependencies and no locks: acquisition.cpp keeps one
 * acquisition_tag_sched_t per registry tag (allocated in acquisition_init(),
 * index = registry index = tag_runtime index) and uses it from the
 * acquisition task only.
 *
 * One read in flight per tag:
 *  - A tag is PENDING from the moment its read was posted to the dispatcher
 *    (protocol_dispatcher_post() returned SYS_OK) until any response with its
 *    tagId arrives (a value or a failure, from a read or a write: tokens are
 *    tag IDs, ISS-009). A pending tag is not posted again.
 *  - A mark older than the pending timeout (the value max age, ADR 0014) is
 *    dropped: a reply lost on a full queue, a request dropped by a dispatcher
 *    restart, a tag no service ever answers (CAN today) or a write echo that
 *    posts nothing never block a tag for good. A late reply to the old request
 *    then clears the newer mark too: at most one extra read in flight, once.
 *
 * Per read, in this order (acquisition_plan_read):
 *   pending           -> ACQ_READ_WAIT  (the poll decision is not asked)
 *   decision POLL     -> ACQ_READ_SEND
 *   decision PROBE    -> ACQ_READ_SEND  (the slave's one probe of this period)
 *   decision SKIP     -> ACQ_READ_SKIP  (not sent; the value is marked invalid)
 * The decision is a callback so it is only asked for a read that will really
 * be sent: modbus_poll_decision() consumes a probe when it returns PROBE (a probe
 * whose post then fails is given back with modbus_probe_cancel()).
 *
 * Time is uint32 milliseconds (millis()); ages use unsigned subtraction, so a
 * millis() wrap is handled.
 */

#include <stdbool.h>
#include <stdint.h>
#include "tag_types.h"
#include "modbus_health.h"  /* modbus_poll_t (hardware-free) */

#ifdef __cplusplus
extern "C" {
#endif

/* Scan state of one tag. A zero-initialised entry is idle (not pending). */
typedef struct {
  uint32_t sinceMs;  /* pending: millis() when its read was posted */
  bool pending;      /* a posted read has not been answered yet */
  bool skipped;      /* the last plan was ACQ_READ_SKIP: invalidate the value */
} acquisition_tag_sched_t;

/* Back to idle (not pending, not skipped). NULL is ignored. */
void acquisition_sched_reset(acquisition_tag_sched_t* s);

/* The tag's read was posted at nowMs: pending from now on. NULL is ignored. */
void acquisition_pending_set(acquisition_tag_sched_t* s, uint32_t nowMs);

/* A response with the tag's ID arrived: not pending. NULL is ignored. */
void acquisition_pending_clear(acquisition_tag_sched_t* s);

/* True if the tag is pending at nowMs. A mark older than timeoutMs
 * ((uint32_t)(nowMs - sinceMs) > timeoutMs) is cleared and false returned;
 * exactly timeoutMs old is still pending. Wrap-safe for real ages below
 * 2^32 ms; a sinceMs after nowMs reads as a huge age (cleared). NULL: false. */
bool acquisition_pending_active(acquisition_tag_sched_t* s, uint32_t nowMs, uint32_t timeoutMs);

typedef enum {
  ACQ_READ_WAIT = 0,  /* previous read still pending: not sent, value untouched */
  ACQ_READ_SEND,      /* post the read; acquisition_pending_set() if posted */
  ACQ_READ_SKIP       /* slave DOWN, no probe due: not sent, value invalid */
} acquisition_read_action_t;

/* Poll decision for the tag being planned (modbus_poll_decision in the
 * firmware); ctx is passed through. */
typedef modbus_poll_t (*acquisition_poll_fn_t)(void* ctx);

/* Plans one read of a tag at nowMs (rules in the file comment). Clears
 * s->skipped, then sets it on ACQ_READ_SKIP. decide is called at most once,
 * and only when the tag is not pending; NULL decide = MODBUS_POLL; an unknown
 * decision value is sent (a read never harms). NULL s: never pending. */
acquisition_read_action_t acquisition_plan_read(acquisition_tag_sched_t* s, uint32_t nowMs,
                                                uint32_t pendingTimeoutMs,
                                                acquisition_poll_fn_t decide, void* ctx);

/* Returns s->skipped and clears it. NULL: false. */
bool acquisition_take_skipped(acquisition_tag_sched_t* s);

/* ------------------------------------------------------------ DOWN sweep
 * When a slave goes DOWN, its tags are marked invalid at once instead of at
 * their max age. The task remembers the slave health generation
 * (modbus_slave_generation()) of its last complete sweep and sweeps again when
 * it changed (or before the first sweep of a task run). */

/* Set of slave IDs (0..255). A zero-initialised set is empty. */
typedef struct {
  uint8_t bits[32];
} acquisition_slave_set_t;

void acquisition_slave_set_clear(acquisition_slave_set_t* set);         /* NULL ignored */
void acquisition_slave_set_add(acquisition_slave_set_t* set, uint8_t slaveId);  /* NULL ignored */
bool acquisition_slave_set_has(const acquisition_slave_set_t* set, uint8_t slaveId);  /* NULL: false */
bool acquisition_slave_set_empty(const acquisition_slave_set_t* set);   /* NULL: true */

/* Generation of the last complete sweep. Zero-initialised: no sweep yet. */
typedef struct {
  uint32_t generation;
  bool swept;
} acquisition_down_sweep_t;

/* True if a sweep is needed: none done yet, or generation differs from the
 * one of the last sweep (any difference, so a wrap is handled). NULL: true. */
bool acquisition_down_sweep_due(const acquisition_down_sweep_t* s, uint32_t generation);

/* A sweep for `generation` (read before the sweep started) is complete.
 * Call only when it really ran (not on a lock timeout), so the next pass
 * retries. NULL is ignored. */
void acquisition_down_sweep_done(acquisition_down_sweep_t* s, uint32_t generation);

/* True if the sweep invalidates this tag: a Modbus tag whose slave is in
 * `down`. NULL tag or set: false. */
bool acquisition_down_sweep_hits(const tag_config_t* tag, const acquisition_slave_set_t* down);

#ifdef __cplusplus
}
#endif

#endif
