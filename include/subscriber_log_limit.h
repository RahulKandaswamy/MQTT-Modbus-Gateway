#ifndef SUBSCRIBER_LOG_LIMIT_H
#define SUBSCRIBER_LOG_LIMIT_H

/**
 * @file subscriber_log_limit.h
 * @brief Line limit for the subscriber's WARN lines (ISS-013 review,
 *        firmware-conventions section 8). Pure, no locks: host-tested in
 *        test/test_subscriber_log_limit.
 *
 * Rule (one subscriber_log_slot_t per source): up to SUBSCRIBER_LOG_BURST
 * lines per window of SUBSCRIBER_LOG_WINDOW_MS; the window starts with the
 * first line after the previous window ended. So a single operator mistake,
 * or a few, always log; only a flood (a sender repeating a bad setpoint at
 * 10 Hz) is cut. Events left out are counted:
 *   - the next logged line of that source carries the count;
 *   - if no line follows, a flush (subscriber_log_slot_take_flush, called
 *     periodically) hands the count over for one summary line once the
 *     window has ended. The summary counts as the first line of a new window.
 *
 * Rejected commands: one slot per tag (subscriber_log_limit_t, up to
 * SUBSCRIBER_LOG_SLOTS tags, keyed by tagId; SUBSCRIBER_LOG_KEY_UNKNOWN_TOPIC
 * for commands on a topic without a tag). A slot with a pending count is never
 * given to another key; when no slot can be had the line is logged without
 * limit (never hidden).
 * Queue-full drops in subscriber_post: one global slot, guarded by the caller
 * (spinlock), see subscriber.cpp.
 *
 * Time: uint32 ms, unsigned subtraction (wrap-safe). Zero-initialised structs
 * are valid and empty.
 */

#include <stdbool.h>
#include <stdint.h>

#include "subscriber_command.h"

#define SUBSCRIBER_LOG_WINDOW_MS 10000u
#define SUBSCRIBER_LOG_BURST 3u
#define SUBSCRIBER_LOG_SLOTS 16u

/* Key for commands on a topic that has no tag (tagIds stop at TAG_ID_MAX). */
#define SUBSCRIBER_LOG_KEY_UNKNOWN_TOPIC 0xFFFFFFFFUL

typedef struct {
  uint32_t windowStartMs;
  uint8_t lines;        /* lines logged in the window; 0 = no window */
  uint32_t notLogged;   /* events left out since the last line (saturating) */
} subscriber_log_slot_t;

/* One event at nowMs. True: log it now, *notLoggedBefore (may be NULL) gets the
 * count left out since the last line, which restarts. False: counted.
 * NULL s: true, count 0. */
bool subscriber_log_slot_hit(subscriber_log_slot_t* s, uint32_t nowMs, uint32_t* notLoggedBefore);

/* A pending count whose window has ended at nowMs: true, *notLogged gets it,
 * the count restarts and the summary line opens a new window. */
bool subscriber_log_slot_take_flush(subscriber_log_slot_t* s, uint32_t nowMs, uint32_t* notLogged);

typedef struct {
  bool used;
  uint32_t key;
  subscriber_log_slot_t slot;
  subscriber_cmd_result_t lastResult;  /* reason of the last event left out */
} subscriber_log_entry_t;

typedef struct {
  subscriber_log_entry_t entry[SUBSCRIBER_LOG_SLOTS];
  uint8_t cursor;  /* round robin of the flush */
} subscriber_log_limit_t;

/* One rejected command of `key` (a tagId) with result `res` at nowMs. */
bool subscriber_log_limit_hit(subscriber_log_limit_t* l, uint32_t key, subscriber_cmd_result_t res,
                              uint32_t nowMs, uint32_t* notLoggedBefore);

/* One summary for a key with a pending count whose window has ended (round
 * robin): true and *key, *notLogged, *lastResult filled. */
bool subscriber_log_limit_take_flush(subscriber_log_limit_t* l, uint32_t nowMs, uint32_t* key,
                                     uint32_t* notLogged, subscriber_cmd_result_t* lastResult);

#endif
