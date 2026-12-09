#ifndef MODBUS_HEALTH_H
#define MODBUS_HEALTH_H

/**
 * @file modbus_health.h
 * @brief Host-testable per-slave health of the Modbus bus (ISS-010).
 *
 * No Arduino / FreeRTOS dependencies and no locks: modbus_service.cpp keeps
 * one modbus_health_t under a spinlock, records the outcome of every request
 * from the eModbus callbacks and answers modbus_poll_decision() for the
 * acquisition task with it.
 *
 * Outcome of one request (modbus_health_classify_error / _decode):
 *   ANSWER       a good reply (a value, or the echo of a write)      -> alive
 *   REFUSED      the slave answered but refused (exception 01-08 and
 *                any other exception code below 0xE0), or our decoder
 *                rejected a reply that did arrive                    -> alive
 *   NO_REPLY     no answer: TIMEOUT, gateway path unavailable (0A),
 *                gateway target did not respond (0B)                 -> against
 *   BAD_REPLY    something arrived but not a usable answer: CRC,
 *                length, function code mismatch, and any other
 *                communication error eModbus reports                 -> against
 *   NEUTRAL      a reply that cannot be attributed: SERVER_ID_MISMATCH
 *                (on RTU usually another slave's late reply landing in
 *                this request's window)                              -> ignored
 *   LOCAL        never reached the bus (queue full, parameter errors,
 *                empty message): says nothing about the slave        -> ignored
 * Reads and writes count the same.
 *
 * Limit of the classification: eModbus reports a slave's exception reply as
 * its raw exception byte (ModbusMessage::getError()), in the same Error space
 * as its own codes (0xE0 and up). A slave that sent an exception code of 0xE0
 * or more would therefore be classified as that library error (e.g. 0xE0 as
 * TIMEOUT: NO_REPLY, and a temporary failure, see "fail kind"). An exception
 * reply with code 0x00, or one cut short after [slave][fc|0x80], makes
 * getError() return SUCCESS: it goes to onData, where the decoder returns
 * EXCEPTION (or SHORT): REFUSED, final. Standard exception codes are 01-0B,
 * so neither is expected.
 *
 * Per slave (only the slave IDs of tracked tags, modbus_health_tag_tracked,
 * added once at init, at most MODBUS_HEALTH_MAX_SLAVES; others are not tracked
 * and always polled):
 *   UP   -> DOWN after MODBUS_SLAVE_DOWN_AFTER NO_REPLY / BAD_REPLY outcomes
 *           in a row. An ANSWER or REFUSED outcome resets the count.
 *   DOWN -> UP at once on any ANSWER or REFUSED outcome (a probe, or a late
 *           reply to a request queued before it went down).
 *   While DOWN, modbus_health_decide() hands out one PROBE per period and
 *   SKIP otherwise. The first probe is due MODBUS_SLAVE_PROBE_FIRST_MS after
 *   the slave went down; each probe handed out doubles the period for the
 *   next one, up to MODBUS_SLAVE_PROBE_MAX_MS (10, 20, 40 ... 300 s). An
 *   answer brings the slave UP; the next time it goes down starts at 10 s
 *   again. A failed probe changes nothing else, so late failures of requests
 *   queued before the slave went down do not stretch the period.
 *   Probes rotate over the slave's tracked tags (registry order, wrapping):
 *   a due probe goes to the tag after the one that took the last probe
 *   (modbus_health_next_probe_tag), so one register that never answers
 *   cannot keep a slave DOWN. If that tag does not ask for it (its read is
 *   still pending) within MODBUS_SLAVE_PROBE_GRACE_MS after the probe became
 *   due, any tracked tag of the slave may take it.
 *   A probe that never reached the bus is given back
 *   (modbus_health_probe_cancel): due again at once, same tag.
 *
 * Log lines for transitions are limited per slave: at most one per
 * MODBUS_HEALTH_LOG_INTERVAL_MS. A transition inside the interval is counted;
 * once the interval has passed, modbus_health_take_deferred_log() hands out
 * one line with the slave's current state and the number of changes not
 * logged, so the log never ends on a state the slave has left.
 *
 * Time is uint32 milliseconds (millis()) handed in by the caller; elapsed
 * times use unsigned subtraction, so a millis() wrap is handled. A time up to
 * MODBUS_HEALTH_MAX_SKEW_MS before the last stamp (two tasks that read
 * millis() before taking the lock) is out of order, not a wrap: elapsed 0.
 *
 * A zero-initialised modbus_health_t is a valid empty table.
 */

#include <stdbool.h>
#include <stdint.h>
#include "modbus_codec.h"  /* modbus_decode_result_t, read checks (hardware-free) */

#ifdef __cplusplus
extern "C" {
#endif

/* Failed requests in a row (NO_REPLY / BAD_REPLY) that take a slave DOWN. */
#define MODBUS_SLAVE_DOWN_AFTER 3u
/* First probe period after a slave went down, and the cap of the doubling. */
#define MODBUS_SLAVE_PROBE_FIRST_MS 10000u
#define MODBUS_SLAVE_PROBE_MAX_MS 300000u
/* A due probe that the tag next in the rotation has not taken after this
 * long may be taken by any tracked tag of the slave. */
#define MODBUS_SLAVE_PROBE_GRACE_MS 10000u
/* Distinct slave IDs tracked; more are logged at init and always polled. */
#define MODBUS_HEALTH_MAX_SLAVES 32u
/* At most one UP/DOWN log line per slave per this interval. */
#define MODBUS_HEALTH_LOG_INTERVAL_MS 10000u
/* Wait after a failed bus event post before the next try. */
#define MODBUS_BUS_EVENT_RETRY_MS 5000u
/* Out-of-order window (see above). */
#define MODBUS_HEALTH_MAX_SKEW_MS 60000u
/* A set of slave IDs 0..255: bit (id & 7) of byte (id >> 3). */
#define MODBUS_SLAVE_BITMAP_BYTES 32u

/* eModbus 1.7.6 Error codes (ModbusTypeDefs.h) used by the classifier;
 * modbus_service.cpp static_asserts that they match the library. */
#define MODBUS_ERR_SUCCESS                0x00u
#define MODBUS_ERR_ILLEGAL_FUNCTION       0x01u
#define MODBUS_ERR_ILLEGAL_DATA_ADDRESS   0x02u
#define MODBUS_ERR_ILLEGAL_DATA_VALUE     0x03u
#define MODBUS_ERR_SERVER_DEVICE_FAILURE  0x04u
#define MODBUS_ERR_ACKNOWLEDGE            0x05u
#define MODBUS_ERR_SERVER_DEVICE_BUSY     0x06u
#define MODBUS_ERR_NEGATIVE_ACKNOWLEDGE   0x07u
#define MODBUS_ERR_MEMORY_PARITY_ERROR    0x08u
#define MODBUS_ERR_GATEWAY_PATH_UNAVAIL   0x0Au
#define MODBUS_ERR_GATEWAY_TARGET_NO_RESP 0x0Bu
#define MODBUS_ERR_TIMEOUT                0xE0u
#define MODBUS_ERR_INVALID_SERVER         0xE1u
#define MODBUS_ERR_CRC_ERROR              0xE2u
#define MODBUS_ERR_FC_MISMATCH            0xE3u
#define MODBUS_ERR_SERVER_ID_MISMATCH     0xE4u
#define MODBUS_ERR_PACKET_LENGTH_ERROR    0xE5u
#define MODBUS_ERR_PARAMETER_COUNT_ERROR  0xE6u
#define MODBUS_ERR_PARAMETER_LIMIT_ERROR  0xE7u
#define MODBUS_ERR_REQUEST_QUEUE_FULL     0xE8u
#define MODBUS_ERR_ILLEGAL_IP_OR_PORT     0xE9u
#define MODBUS_ERR_IP_CONNECTION_FAILED   0xEAu
#define MODBUS_ERR_TCP_HEAD_MISMATCH      0xEBu
#define MODBUS_ERR_EMPTY_MESSAGE          0xECu
#define MODBUS_ERR_ASCII_FRAME_ERR        0xEDu
#define MODBUS_ERR_ASCII_CRC_ERR          0xEEu
#define MODBUS_ERR_ASCII_INVALID_CHAR     0xEFu
#define MODBUS_ERR_BROADCAST_ERROR        0xF0u
#define MODBUS_ERR_UNDEFINED_ERROR        0xFFu

typedef enum {
  MODBUS_OUTCOME_ANSWER = 0,  /* good reply: alive */
  MODBUS_OUTCOME_REFUSED,     /* answered, refused or rejected by our decoder: alive */
  MODBUS_OUTCOME_NO_REPLY,    /* no answer: counts against the slave */
  MODBUS_OUTCOME_BAD_REPLY,   /* unusable answer: counts against the slave */
  MODBUS_OUTCOME_LOCAL,       /* never reached the bus: not recorded */
  MODBUS_OUTCOME_NEUTRAL      /* reached the bus, reply not attributable: not recorded */
} modbus_outcome_t;

/* What the acquisition task does with one read (modbus_health_decide). */
typedef enum {
  MODBUS_POLL = 0,   /* slave UP (or not tracked): send the read as normal */
  MODBUS_PROBE,      /* slave DOWN, probe due: send this one read */
  MODBUS_SKIP        /* slave DOWN, no probe due: do not send; the tag is invalid */
} modbus_poll_t;

typedef enum {
  MODBUS_HEALTH_NO_CHANGE = 0,
  MODBUS_HEALTH_WENT_DOWN,
  MODBUS_HEALTH_CAME_UP
} modbus_health_change_t;

/* Result of modbus_health_record(), for the log line written after the lock. */
typedef struct {
  modbus_health_change_t change;
  uint8_t slaveId;
  uint8_t failCount;          /* WENT_DOWN: failed requests in a row */
  uint8_t failCode;           /* WENT_DOWN: error code of the last one */
  modbus_outcome_t failKind;  /* WENT_DOWN: NO_REPLY or BAD_REPLY (the last one) */
  uint32_t probeMs;           /* WENT_DOWN: first probe period */
  uint32_t downForMs;         /* CAME_UP: time spent DOWN */
  bool allDown;               /* after the change: modbus_health_all_down() */
  bool log;                   /* a change: write its line now (per-slave limit) */
  uint16_t notLogged;         /* log: earlier changes of this slave not logged */
} modbus_health_transition_t;

/* One deferred line (modbus_health_take_deferred_log): the slave's state now
 * and how many of its changes were not logged. */
typedef struct {
  uint8_t slaveId;
  bool down;
  uint16_t notLogged;
  uint8_t failCode;           /* down: error code of the last failed request */
  modbus_outcome_t failKind;  /* down: NO_REPLY or BAD_REPLY */
} modbus_health_log_t;

typedef struct {
  uint8_t slaveId;
  bool down;
  uint8_t failStreak;          /* NO_REPLY / BAD_REPLY in a row (saturating) */
  uint8_t lastFailCode;        /* error code of the last failed request */
  modbus_outcome_t lastFailKind;
  uint32_t downSinceMs;        /* DOWN: time of the transition */
  uint32_t probeFromMs;        /* DOWN: transition or last probe handed out */
  uint32_t probePeriodMs;      /* DOWN: wait after probeFromMs for the next probe */
  /* Probe rotation: the tag that took the last probe (kept across UP/DOWN). */
  bool hasLastProbe;
  uint32_t lastProbeTagId;
  /* The last probe handed out, for modbus_health_probe_cancel(): the values
   * it replaced. Valid while probeOut. */
  bool probeOut;
  uint32_t prevProbeFromMs;
  uint32_t prevProbePeriodMs;
  bool prevHasLastProbe;
  uint32_t prevLastProbeTagId;
  /* Per-slave log limit. */
  bool logEver;                /* a line was logged for this slave */
  uint32_t logLastMs;          /* time of the last line */
  uint16_t logSuppressed;      /* changes since then not logged (saturating) */
} modbus_slave_health_t;

typedef struct {
  modbus_slave_health_t slave[MODBUS_HEALTH_MAX_SLAVES];
  uint8_t slot[256];           /* slave ID -> index + 1; 0 = not tracked */
  uint8_t untrackedBits[32];   /* slave IDs refused because the table was full */
  uint8_t count;               /* tracked slaves */
  uint8_t downCount;           /* tracked slaves DOWN */
  uint16_t untracked;          /* distinct slave IDs not tracked */
  uint8_t logCursor;           /* round robin of modbus_health_take_deferred_log */
  uint32_t generation;         /* +1 on every UP/DOWN transition (wraps) */
  /* Slave IDs that went DOWN since the last modbus_health_take_went_down()
   * (bit id & 7 of byte id >> 3), ISS-048. */
  uint8_t wentDownBits[MODBUS_SLAVE_BITMAP_BYTES];
} modbus_health_t;

/* Outcome of an eModbus onError code. Exception codes 01-08 and any other
 * code below 0xE0 (only a slave's exception reply carries those) -> REFUSED;
 * TIMEOUT, 0A, 0B, IP_CONNECTION_FAILED -> NO_REPLY; CRC, length, function
 * code, TCP header and ASCII frame errors, UNDEFINED_ERROR and any unknown
 * code from 0xE0 up -> BAD_REPLY; SERVER_ID_MISMATCH -> NEUTRAL; SUCCESS,
 * INVALID_SERVER, parameter errors, REQUEST_QUEUE_FULL, ILLEGAL_IP_OR_PORT,
 * EMPTY_MESSAGE, BROADCAST_ERROR -> LOCAL. */
modbus_outcome_t modbus_health_classify_error(uint8_t errorCode);

/* Outcome of a reply that reached onData, by its decode result: OK and
 * WRITE_ECHO -> ANSWER; every other result (exception, SHORT, BYTECOUNT,
 * NOT_FINITE, ..., unknown values) -> REFUSED: the slave did answer. */
modbus_outcome_t modbus_health_classify_decode(modbus_decode_result_t result);

/* ------------------------------------------------------------ fail kind
 * Temporary or final: what a failed read means for the tag's last good value
 * (ISS-048). Health (above) asks "is the slave alive?"; this asks "is the
 * last value still trustworthy?". A slave that answers every other request
 * stays UP (3 in a row rule), so a single miss must not flip its tags.
 *   temporary  no usable answer this time; the last good value stays valid.
 *              Bounded by the value's maximum age (ADR 0014) and by the
 *              slave going DOWN (ADR 0015).
 *   final      the slave or the configuration says the value is not there;
 *              the tag is invalid at once.
 *
 * eModbus error (onError, or addRequest's return), modbus_fail_is_temporary_error:
 *   code                          health      kind        why
 *   TIMEOUT, 0A, 0B,
 *   IP_CONNECTION_FAILED          NO_REPLY    temporary   nobody answered this time
 *   CRC, FC_MISMATCH,
 *   PACKET_LENGTH, TCP_HEAD,
 *   ASCII_FRAME/CRC/INVALID_CHAR  BAD_REPLY   temporary   noise or a broken frame
 *   UNDEFINED_ERROR, unknown
 *   codes from 0xE0 up            BAD_REPLY   final       unknown: do not hide it
 *   SERVER_ID_MISMATCH            NEUTRAL     temporary   another slave's late reply
 *   05 ACKNOWLEDGE,
 *   06 SERVER_DEVICE_BUSY         REFUSED     temporary   the slave says "try later"
 *                                                         (Modbus spec): it has no
 *                                                         answer now, not a "no"
 *   01-04, 07, 08 and any other
 *   exception code below 0xE0     REFUSED     final       the slave refused the read
 *   REQUEST_QUEUE_FULL            LOCAL       temporary   the queue drains
 *   INVALID_SERVER, PARAMETER_*,
 *   ILLEGAL_IP_OR_PORT,
 *   EMPTY_MESSAGE, BROADCAST,
 *   SUCCESS                       LOCAL       final       the request itself is refused
 *                                                         (slave id, quantity); it would
 *                                                         be refused again every scan
 * A reply our decoder rejects (modbus_fail_is_temporary_decode): every result
 * (EXCEPTION, BAD_FC, BAD_QUANTITY, BAD_TYPE, BAD_ORDER, SHORT, LONG,
 * BYTECOUNT, BAD_PARAM, NOT_FINITE, unknown) is final: the slave answered
 * (health REFUSED) and the answer is not a value. With eModbus 1.7.6 an
 * exception reply normally goes to onError with its code (table above). Two
 * exceptions to that (see "Limit of the classification" at the top): an
 * exception with code 0x00 or cut short after [slave][fc|0x80] reaches the
 * decoder (EXCEPTION / SHORT: final, harmless); an exception code of 0xE0 or
 * more is read as that library code (0xE0 as TIMEOUT: temporary). Standard
 * codes are 01-0B.
 * A read that failed before the bus (modbus_fail_is_temporary_local):
 *   NOT_INITIALISED  final       Modbus init failed: lasts until reboot
 *   BAD_REQUEST      final       NULL request or tag, not a Modbus tag
 *   READ_REFUSED     final       write function code or a type no read decodes
 *   LOCK_TIMEOUT     temporary   the Modbus mutex was busy this time
 *   UNLOCK_FAILED    temporary   only after addRequest() queued the request:
 *                                its own reply decides (not expected)
 * addRequest() refusing the request: by its error code (table above).
 * Unknown values of any input: final. Zero (MODBUS_ERR_SUCCESS, decode OK,
 * MODBUS_LOCAL_NOT_INITIALISED) is final.
 * Untracked slaves (not in the health table: beyond MODBUS_HEALTH_MAX_SLAVES,
 * or the table is empty) never go DOWN, so only the maximum age would bound a
 * held value: every failure of their tags is final
 * (modbus_health_fail_temporary). */

/* Why a read failed before it reached the bus (modbus_read_request). */
typedef enum {
  MODBUS_LOCAL_NOT_INITIALISED = 0,
  MODBUS_LOCAL_BAD_REQUEST,
  MODBUS_LOCAL_READ_REFUSED,
  MODBUS_LOCAL_LOCK_TIMEOUT,
  MODBUS_LOCAL_UNLOCK_FAILED
} modbus_local_cause_t;

/* True if a request that ended with eModbus error errorCode (onError, or
 * the return of addRequest) is a temporary failure for its tag. */
bool modbus_fail_is_temporary_error(uint8_t errorCode);

/* True if a reply the decoder answered with `result` is a temporary failure:
 * never (false also for OK / WRITE_ECHO, which are not failures). */
bool modbus_fail_is_temporary_decode(modbus_decode_result_t result);

/* True if a read that failed locally for `cause` is a temporary failure. */
bool modbus_fail_is_temporary_local(modbus_local_cause_t cause);

/* The kind actually reported for a failure of `tag`: `temporary` (one of the
 * three helpers above) only if tag is a Modbus tag whose slave is tracked in
 * h (modbus_health_is_tracked; DOWN or UP); false otherwise, and for NULL h
 * or tag. Uses the slave, not modbus_health_tag_tracked(tag): a write-only
 * tag of a tracked slave keeps the kind. */
bool modbus_health_fail_temporary(const modbus_health_t* h, const tag_config_t* tag,
                                  bool temporary);

/* Short constant name of an eModbus error code for logs ("TIMEOUT",
 * "CRC_ERROR", ...); "EXCEPTION" for other codes below 0xE0, "UNKNOWN" from
 * 0xE0 up. */
const char* modbus_health_error_name(uint8_t errorCode);

/* True if the tag's slave belongs in the table and its reads are decided by
 * it: a Modbus tag that is read (not WRITE_ONLY) with a read function code
 * and a data type that read can decode (modbus_is_read_fc,
 * modbus_read_type_supported). Other tags never reach the bus as reads (the
 * read is refused locally): they must never take a probe. NULL: false. */
bool modbus_health_tag_tracked(const tag_config_t* tag);

/* Registry access for modbus_health_next_probe_tag (tag_get_at). */
typedef const tag_config_t* (*modbus_health_tag_at_fn)(uint16_t index);

/* The tag next in slaveId's probe rotation: among the tracked tags of the
 * slave (indexes 0 .. count-1 of tagAt, NULL entries skipped), the first one
 * after the tag with afterTagId, wrapping to the first; the first one if
 * hasAfter is false or afterTagId is not among them. False (nothing written)
 * if the slave has no tracked tag or tagAt / outTagId is NULL. O(count). */
bool modbus_health_next_probe_tag(modbus_health_tag_at_fn tagAt, uint16_t count, uint8_t slaveId,
                                  bool hasAfter, uint32_t afterTagId, uint32_t* outTagId);

/* Empties the table (all slaves forgotten, generation 0). NULL: no-op. */
void modbus_health_reset(modbus_health_t* h);

/* Tracks slaveId (UP). True if tracked (now or already); false if the table
 * is full (counted once per distinct ID in h->untracked) or h is NULL. */
bool modbus_health_add_slave(modbus_health_t* h, uint8_t slaveId);

/* Records the outcome of one request to slaveId at nowMs; failCode is the
 * eModbus error code (ignored for ANSWER / REFUSED). Untracked slaves, LOCAL
 * and NEUTRAL outcomes and NULL h change nothing. *out (if not NULL) always
 * gets the transition (NO_CHANGE when none); for a change, out->log says
 * whether to log it now (per-slave limit) and out->notLogged how many earlier
 * changes of the slave were not logged. */
void modbus_health_record(modbus_health_t* h, uint8_t slaveId, modbus_outcome_t outcome,
                          uint8_t failCode, uint32_t nowMs, modbus_health_transition_t* out);

/* True if slaveId is tracked, DOWN and its probe is due at nowMs. Then
 * *hasLast / *lastTagId (if not NULL) get the tag that took the last probe,
 * for modbus_health_next_probe_tag(). Changes nothing. */
bool modbus_health_probe_due(const modbus_health_t* h, uint8_t slaveId, uint32_t nowMs,
                             bool* hasLast, uint32_t* lastTagId);

/* Decision for one read of tag `tagId` of slaveId at nowMs: POLL if not
 * tracked or UP. For a DOWN slave whose probe is due: PROBE if tagId is
 * nextTagId (the rotation, modbus_health_next_probe_tag) or the probe has
 * been due for MODBUS_SLAVE_PROBE_GRACE_MS; the probe is then consumed (the
 * next one is due a doubled period from now, tagId is the rotation's new
 * last). Otherwise SKIP. NULL h: POLL. */
modbus_poll_t modbus_health_decide(modbus_health_t* h, uint8_t slaveId, uint32_t tagId,
                                   uint32_t nextTagId, uint32_t nowMs);

/* modbus_health_decide for a tag: POLL without touching the table for a tag
 * that is not tracked (modbus_health_tag_tracked: not Modbus, write-only,
 * refused read, NULL). */
modbus_poll_t modbus_health_decide_tag(modbus_health_t* h, const tag_config_t* tag,
                                       uint32_t nextTagId, uint32_t nowMs);

/* Gives back the last probe of slaveId if tagId took it, it was not given
 * back yet and the slave is still DOWN: its period, start and rotation are
 * restored, so it is due again at once (the same tag first). For a probe that
 * never reached the bus. True if a probe was given back. */
bool modbus_health_probe_cancel(modbus_health_t* h, uint8_t slaveId, uint32_t tagId);

/* One deferred log line: a slave with changes not logged whose interval has
 * passed (round robin over the slaves). True and *out filled (its count
 * restarts, the interval starts again at nowMs); false if none. */
bool modbus_health_take_deferred_log(modbus_health_t* h, uint32_t nowMs, modbus_health_log_t* out);

/* True if slaveId is tracked and DOWN. */
bool modbus_health_is_down(const modbus_health_t* h, uint8_t slaveId);

/* True if slaveId is in the table (UP or DOWN). False for NULL h, for an ID
 * never added and for one refused because the table was full. */
bool modbus_health_is_tracked(const modbus_health_t* h, uint8_t slaveId);

/* Went-DOWN latch (ISS-048): every UP -> DOWN transition sets the slave's bit;
 * it stays set whatever happens next (the slave may be UP again) until taken.
 * ORs the latched bits into out (bit id & 7 of byte id >> 3; other bits of
 * out are left as they are) and clears the latch. True if at least one bit
 * was taken. NULL h or out: false, the latch is kept. The caller owns the
 * taken bits: if it cannot apply them now, it must keep them for its next
 * try (they are not handed out again). */
bool modbus_health_take_went_down(modbus_health_t* h, uint8_t out[MODBUS_SLAVE_BITMAP_BYTES]);

/* True if at least one slave is tracked, every tracked slave is DOWN and no
 * slave ID went untracked (untracked slaves count as always UP). */
bool modbus_health_all_down(const modbus_health_t* h);

/* Changes on every UP/DOWN transition of any slave; 0 for NULL. */
uint32_t modbus_health_generation(const modbus_health_t* h);

/* ------------------------------------------------------------ bus event
 * Level-triggered bus event (MODBUS_NETWORK_DOWN / UP): DOWN once when every
 * tracked slave is DOWN, UP once when the first one is back. A failed post is
 * retried MODBUS_BUS_EVENT_RETRY_MS later. Zero-initialised state = bus up,
 * nothing posted (nothing is posted at boot). */
typedef struct {
  bool downPosted;   /* level last posted */
  bool retryWait;    /* the last post failed */
  uint32_t failMs;   /* time of that failure */
} modbus_bus_event_state_t;

typedef enum {
  MODBUS_BUS_EVENT_NONE = 0,
  MODBUS_BUS_EVENT_DOWN,
  MODBUS_BUS_EVENT_UP
} modbus_bus_event_t;

/* The event to post now for the level allDown, or NONE (level already
 * posted, or within the retry wait after a failed post). NULL s: NONE. */
modbus_bus_event_t modbus_bus_event_next(const modbus_bus_event_state_t* s, bool allDown,
                                         uint32_t nowMs);

/* Records the result of posting ev (from modbus_bus_event_next) at nowMs.
 * NONE or NULL s: no-op. */
void modbus_bus_event_result(modbus_bus_event_state_t* s, modbus_bus_event_t ev, bool posted,
                             uint32_t nowMs);

#ifdef __cplusplus
}
#endif

#endif
