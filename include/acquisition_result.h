#ifndef ACQUISITION_RESULT_H
#define ACQUISITION_RESULT_H

/**
 * @file acquisition_result.h
 * @brief Host-testable decision: does a failed read invalidate the tag's
 * value at once (ISS-048)?
 *
 * No Arduino / FreeRTOS dependencies. acquisition.cpp asks it for every
 * failure response and for every read the dispatcher did not take.
 *
 * A good reply stores the value, marks it valid, sets its timestamp (the age
 * reference, ADR 0014) and its changed flag. A failure is either:
 *   final      the value is not there (exception reply, rejected reply such
 *              as NaN, read refused by configuration, dispatcher not running):
 *              the tag is marked invalid at once; value and timestamp stay.
 *   temporary  no usable answer this time (timeout, broken frame, slave busy,
 *              a local queue or lock): nothing is written. The value, valid
 *              flag, timestamp and changed flag stay as they are, so the age
 *              keeps counting from the last good reply and is NOT refreshed.
 * The upper bounds of a held value are unchanged: the maximum age (ADR 0014,
 * acquisition_age.h) and the slave going DOWN after 3 failed requests in a row
 * (ADR 0015, the DOWN sweep in acquisition_sched.h). A temporary failure never
 * makes an invalid tag valid again.
 */

#include <stdbool.h>
#include "system_err.h"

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

#ifdef __cplusplus
}
#endif

#endif
