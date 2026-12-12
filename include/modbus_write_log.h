#ifndef MODBUS_WRITE_LOG_H
#define MODBUS_WRITE_LOG_H

/**
 * @file modbus_write_log.h
 * @brief Host-testable write result log: written values and line limit (ISS-009).
 *
 * No Arduino / FreeRTOS dependencies and no locks (tested in
 * test/test_modbus_write_log). modbus_service.cpp keeps one
 * modbus_write_values_t and one modbus_write_log_t under one spinlock and
 * logs outside it. Until MQTT acknowledgements exist (Q-003) these log lines
 * are the operator's only feedback on a command, so the rules below make sure
 * a failed write is never the silent last event of a tag.
 *
 * Written values (modbus_write_values_*): eModbus RTU has one worker that
 * handles its queue in order and calls back exactly once per queued request,
 * so write replies arrive in the order the writes were queued. One FIFO for
 * all tags: modbus_write_request() records {tag, value} before addRequest()
 * (and takes it back with _unsent if addRequest refused it); the callback of
 * a write takes the oldest entry. If the oldest entry belongs to another tag
 * (not expected) the value is reported unknown ("?"). When the FIFO is full,
 * further writes are only counted (value unknown) until both the FIFO and the
 * count are drained, so the order is never broken.
 *
 * Line limit (modbus_write_log_result): per tag, up to MODBUS_WRITE_LOG_BURST
 * lines per window of MODBUS_WRITE_LOG_INTERVAL_MS (the window starts with the
 * first line after the previous window ended). Operator commands therefore
 * always log; only a flood is cut. A result that is not logged is counted, by
 * kind (failed / confirmed), and the kind of the last one is kept:
 *   - the tag's next logged line, of either kind, carries the counts and the
 *     kind of the last result left out (modbus_write_not_logged_text), so a
 *     "confirmed" line never hides a later failure;
 *   - if a failure was left out and no line follows, the periodic flush
 *     (modbus_write_log_take_flush, from the dispatcher task) logs one summary
 *     line once the tag's window has ended, with the last failure's value and
 *     error. Confirmations left out alone are not flushed (harmless; they
 *     appear in the next line).
 * Up to MODBUS_WRITE_LOG_SLOTS tags are tracked. A slot holding a failure not
 * yet logged is never given to another tag; if no slot can be had, the result
 * is logged without limit (never hidden).
 *
 * Time: uint32 ms (millis()), unsigned subtraction (wrap-safe). A time slightly
 * before the window start (two tasks that read millis() before the spinlock)
 * looks like a long gap: it starts a new window (one extra line at most).
 *
 * Zero-initialised structs are valid and empty.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "tag_types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MODBUS_WRITE_LOG_INTERVAL_MS 1000u
#define MODBUS_WRITE_LOG_BURST 5u
#define MODBUS_WRITE_LOG_SLOTS 16u
#define MODBUS_WRITE_VALUES_DEPTH 16u
/* Buffer sizes for the text helpers (enough for every value / count). */
#define MODBUS_WRITE_VALUE_TEXT_MAX 24u
#define MODBUS_WRITE_NOT_LOGGED_TEXT_MAX 128u

/* A written value, as the command gave it (numeric types and BOOL). */
typedef struct {
  bool known;       /* false: not recorded (FIFO overflow, mismatch, unsupported type) */
  tag_type_t type;
  union {
    bool b;
    uint16_t u16;
    int16_t i16;
    uint32_t u32;
    int32_t i32;
    float f32;
  } v;
} modbus_write_value_t;

/* ------------------------------------------------------------ written values */

typedef struct {
  uint32_t tagId;
  modbus_write_value_t value;
} modbus_write_sent_t;

typedef struct {
  modbus_write_sent_t ring[MODBUS_WRITE_VALUES_DEPTH];
  uint8_t head;       /* oldest entry */
  uint8_t count;      /* entries in ring */
  uint32_t overflow;  /* writes queued after the ring was full (values unknown) */
} modbus_write_values_t;

/* Records a write of `value` (read as `type`) to tagId, about to be queued.
 * NULL q: no-op. NULL value or a type that is not BOOL / numeric: recorded as
 * unknown (the entry still keeps the order). */
void modbus_write_values_sent(modbus_write_values_t* q, uint32_t tagId, tag_type_t type,
                              const tag_value_t* value);

/* Takes back the write recorded last (addRequest refused it: no reply will
 * come). NULL q or nothing recorded: no-op. */
void modbus_write_values_unsent(modbus_write_values_t* q);

/* The value of the oldest outstanding write, which this reply for tagId ends
 * (the entry is removed). Unknown if nothing is recorded, the oldest write was
 * only counted (overflow), it belongs to another tag, or q is NULL. */
modbus_write_value_t modbus_write_values_result(modbus_write_values_t* q, uint32_t tagId);

/* ------------------------------------------------------------ line limit */

typedef struct {
  bool used;
  uint32_t tagId;
  uint32_t windowStartMs;
  uint8_t lines;                 /* lines logged in the window; 0 = no window */
  uint32_t notLoggedFail;        /* since the tag's last line (saturating) */
  uint32_t notLoggedOk;
  bool lastNotLoggedFailed;      /* kind of the last result not logged */
  modbus_write_value_t failValue;  /* last failure not logged */
  uint8_t failCode;              /* its eModbus error code, or decode result */
  bool failIsDecode;             /* failCode is a modbus_decode_result_t */
} modbus_write_log_slot_t;

typedef struct {
  modbus_write_log_slot_t slot[MODBUS_WRITE_LOG_SLOTS];
  uint8_t cursor;                /* round robin of the flush */
} modbus_write_log_t;

/* Whether to log one write result, and what the line must add. */
typedef struct {
  bool log;
  uint32_t notLoggedFail;        /* log: results of this tag left out since its last line */
  uint32_t notLoggedOk;
  bool lastNotLoggedFailed;      /* log: the last of them was a failure */
} modbus_write_line_t;

/* Records one write result of tagId at nowMs (failed: failCode / failIsDecode
 * and value are kept for a later flush line). Logged: the counts left out are
 * handed over and restart. NULL s: logged, no counts. */
modbus_write_line_t modbus_write_log_result(modbus_write_log_t* s, uint32_t tagId, bool failed,
                                            const modbus_write_value_t* value, uint8_t failCode,
                                            bool failIsDecode, uint32_t nowMs);

/* One summary line for failures left out. */
typedef struct {
  uint32_t tagId;
  uint32_t notLoggedFail;
  uint32_t notLoggedOk;
  bool lastNotLoggedFailed;
  modbus_write_value_t failValue;
  uint8_t failCode;
  bool failIsDecode;
} modbus_write_flush_t;

/* A tag with failures not logged whose window has ended at nowMs (round
 * robin): true and *out filled; its counts restart and the line counts as the
 * first of a new window. False if none, or s / out NULL. */
bool modbus_write_log_take_flush(modbus_write_log_t* s, uint32_t nowMs, modbus_write_flush_t* out);

/* ------------------------------------------------------------ text */

/* The value as written: BOOL "1" / "0", integers in decimal, FLOAT32 "%g";
 * "?" if unknown. Always NUL-terminated (len > 0). Returns buf. */
const char* modbus_write_value_text(const modbus_write_value_t* value, char* buf, size_t len);

/* "" if nothing was left out, else
 * " (not logged since the last line for this tag: F failed, C confirmed, the
 * last one failed|confirmed)". Always NUL-terminated (len > 0). Returns buf. */
const char* modbus_write_not_logged_text(uint32_t notLoggedFail, uint32_t notLoggedOk,
                                         bool lastNotLoggedFailed, char* buf, size_t len);

#ifdef __cplusplus
}
#endif

#endif
