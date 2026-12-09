#ifndef ACQUISITION_RESULT_H
#define ACQUISITION_RESULT_H

/**
 * @file acquisition_result.h
 * @brief Host-testable effect of a read result on a tag's value (ISS-048).
 *
 * No Arduino / FreeRTOS dependencies and no locks: the acquisition task calls
 * acquisition_apply_response() for every response and
 * acquisition_apply_not_sent() for every read the dispatcher did not take,
 * on the tag's tag_runtime_t, under tag_runtime_lock().
 *
 * A good reply stores the value, marks it valid, sets its timestamp (the age
 * reference, ADR 0014) and its changed flag. A failure is either:
 *   final      the value is not there (exception reply, rejected reply such
 *              as NaN, read refused by configuration, a tag whose slave is not
 *              tracked, dispatcher not running): the tag is marked invalid at
 *              once; value and timestamp stay.
 *   temporary  no usable answer this time (timeout, broken frame, slave busy,
 *              a local queue or lock): nothing is written. The value, valid
 *              flag, timestamp and changed flag stay as they are, so the age
 *              keeps counting from the last good reply and is NOT refreshed.
 * The upper bounds of a held value are unchanged: the maximum age (ADR 0014,
 * acquisition_expire_tag in acquisition_age.h) and the slave going DOWN after
 * 3 failed requests in a row (ADR 0015, the DOWN sweep in acquisition_sched.h,
 * which also catches a slave that went DOWN and came back before the sweep).
 * A temporary failure never makes an invalid tag valid again.
 */

#include <stdbool.h>
#include <stdint.h>
#include "system_err.h"
#include "tag_runtime_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* True if a response with `status` invalidates the tag at once: a failure
 * (status != SYS_OK) that is not temporary. `temporary` is the response's
 * fail kind (protocol_response_t.fail == PROTOCOL_FAIL_TEMPORARY); it is
 * ignored for SYS_OK (not a failure: false). */
bool acquisition_read_fail_invalidates(sys_status_t status, bool temporary);

/* True if a read request that protocol_dispatcher_post() refused with
 * `postStatus` invalidates the tag at once. SYS_ERR_BUSY (dispatcher queue
 * still full after its wait) is a local, temporary problem: false, the value
 * is kept. Any other failure (SYS_ERR_INVALID_STATE: dispatcher not running;
 * SYS_ERR_INVALID_PARAM; any status not documented today): true. SYS_OK (the
 * read was posted): false. */
bool acquisition_not_sent_invalidates(sys_status_t postStatus);

/* What applying a result did to the tag (for the caller's age tracker and
 * log lines). */
typedef enum {
  ACQ_APPLY_NONE = 0,     /* nothing changed: a failure on a tag already
                             invalid, or a NULL argument */
  ACQ_APPLY_STORED,       /* good reply: value, valid, timestamp = now,
                             changed written */
  ACQ_APPLY_KEPT,         /* temporary failure on a valid tag: nothing
                             written, the value stays valid */
  ACQ_APPLY_INVALIDATED   /* final failure on a valid tag: now invalid
                             (value and timestamp kept) */
} acquisition_apply_t;

/* Applies one response to rt (rules in the file comment). `value` is read
 * only for SYS_OK; SYS_OK with a NULL value writes nothing (NONE). nowMs is
 * the timestamp of a good read. NULL rt: NONE. */
acquisition_apply_t acquisition_apply_response(tag_runtime_t* rt, sys_status_t status,
                                               bool temporary, const tag_value_t* value,
                                               uint32_t nowMs);

/* Applies a read the dispatcher refused with postStatus
 * (acquisition_not_sent_invalidates): KEPT (BUSY, tag valid), INVALIDATED
 * (other failure, tag valid) or NONE (tag already invalid, SYS_OK, NULL rt). */
acquisition_apply_t acquisition_apply_not_sent(tag_runtime_t* rt, sys_status_t postStatus);

#ifdef __cplusplus
}
#endif

#endif
