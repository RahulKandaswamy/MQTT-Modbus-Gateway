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
#include "tag_runtime_types.h"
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
 * their max age. With ISS-048 (a timeout keeps the last good value) this is
 * the only place where "DOWN means invalid" is applied to held values.
 *
 * One pass of the task (acquisition_sweep_down):
 *  1. generation = modbus_slave_generation() (read first: a transition after
 *     it is swept again on the next pass);
 *  2. acquisition_down_sweep_due(s, generation): none done yet in this run,
 *     the generation changed, or went-down bits are still kept; else stop;
 *  3. modbus_take_went_down(s->wentDown.bits): ORs in every slave that went
 *     DOWN since the last take, even if it is UP again now (a short DOWN
 *     period between two passes, a lock timeout, a slow log line);
 *  4. acquisition_down_sweep_targets(): wentDown plus the slaves DOWN now;
 *  5. under tag_runtime_lock(): acquisition_down_sweep_invalidate() on every
 *     tag; then acquisition_down_sweep_done(s, generation), which also clears
 *     wentDown. On a lock timeout step 5 is skipped entirely: the taken bits
 *     stay in s (modbus hands them out once) and the next pass retries.
 * A tag of a slave that went DOWN and came back may have a fresh good value
 * by the time of the sweep: it is invalidated too (until its next good read),
 * the safe side. */

/* Set of slave IDs (0..255): bit (id & 7) of byte (id >> 3), the layout of
 * modbus_take_went_down() (MODBUS_SLAVE_BITMAP_BYTES). A zero-initialised set
 * is empty. */
typedef struct {
  uint8_t bits[32];
} acquisition_slave_set_t;

void acquisition_slave_set_clear(acquisition_slave_set_t* set);         /* NULL ignored */
void acquisition_slave_set_add(acquisition_slave_set_t* set, uint8_t slaveId);  /* NULL ignored */
bool acquisition_slave_set_has(const acquisition_slave_set_t* set, uint8_t slaveId);  /* NULL: false */
bool acquisition_slave_set_empty(const acquisition_slave_set_t* set);   /* NULL: true */
/* dst |= src. NULL dst or src: nothing. */
void acquisition_slave_set_merge(acquisition_slave_set_t* dst, const acquisition_slave_set_t* src);

/* Sweep state, task only. Zero-initialised: no sweep yet, nothing kept. */
typedef struct {
  uint32_t generation;              /* of the last complete sweep */
  bool swept;                       /* a sweep completed in this task run */
  acquisition_slave_set_t wentDown; /* taken from modbus, not applied yet */
} acquisition_down_sweep_t;

/* True if a sweep is needed: none done yet, generation differs from the one
 * of the last sweep (any difference, so a wrap is handled), or went-down bits
 * are kept from a pass that could not apply them. NULL: true. */
bool acquisition_down_sweep_due(const acquisition_down_sweep_t* s, uint32_t generation);

/* A sweep for `generation` (read before the sweep started) is complete: the
 * generation is recorded and the kept went-down bits are cleared. Call only
 * when it really ran (not on a lock timeout), so the next pass retries.
 * NULL is ignored. */
void acquisition_down_sweep_done(acquisition_down_sweep_t* s, uint32_t generation);

/* A new task run: the next pass sweeps (a slave may have gone DOWN while
 * acquisition was stopped). Kept went-down bits stay: they were taken from
 * modbus and are not handed out again. NULL is ignored. */
void acquisition_down_sweep_restart(acquisition_down_sweep_t* s);

/* True if the sweep invalidates this tag: a Modbus tag whose slave is in
 * `down`. NULL tag or set: false. */
bool acquisition_down_sweep_hits(const tag_config_t* tag, const acquisition_slave_set_t* down);

/* Registry access (tag_get_at) and the current state of a slave
 * (modbus_slave_is_down) for acquisition_down_sweep_targets. */
typedef const tag_config_t* (*acquisition_tag_at_fn_t)(uint16_t index);
typedef bool (*acquisition_slave_down_fn_t)(uint8_t slaveId, void* ctx);

/* Slaves whose tags this sweep invalidates, into *out (cleared first):
 * s->wentDown plus every slave of a Modbus tag among tagAt(0 .. count-1)
 * (NULL entries skipped) for which isDown says DOWN now; isDown is asked once
 * per distinct slave. NULL s: no kept bits; NULL tagAt or isDown: no slave is
 * asked. NULL out: nothing. */
void acquisition_down_sweep_targets(const acquisition_down_sweep_t* s, acquisition_tag_at_fn_t tagAt,
                                    uint16_t count, acquisition_slave_down_fn_t isDown, void* ctx,
                                    acquisition_slave_set_t* out);

/* Under the runtime lock, for every tag: marks rt invalid if it is valid and
 * acquisition_down_sweep_hits(rt->config, targets). True if it was
 * invalidated (timestamp and value kept). NULL rt or targets: false. */
bool acquisition_down_sweep_invalidate(tag_runtime_t* rt, const acquisition_slave_set_t* targets);

#ifdef __cplusplus
}
#endif

#endif
