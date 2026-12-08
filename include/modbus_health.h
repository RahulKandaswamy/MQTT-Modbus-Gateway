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
 *                any other exception code a slave sends), or our
 *                decoder rejected a reply that did arrive            -> alive
 *   NO_REPLY     no answer: TIMEOUT, gateway path unavailable (0A),
 *                gateway target did not respond (0B)                 -> against
 *   BAD_REPLY    something arrived but not a usable answer: CRC,
 *                length, server ID or function code mismatch, and
 *                any other communication error eModbus reports       -> against
 *   LOCAL        never reached the bus (queue full, parameter errors,
 *                empty message): says nothing about the slave        -> ignored
 * Reads and writes count the same.
 *
 * Per slave (only the slave IDs polled by tags, added once at init, at most
 * MODBUS_HEALTH_MAX_SLAVES; others are not tracked and always polled):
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
 *
 * Time is uint32 milliseconds (millis()) handed in by the caller; elapsed
 * times use unsigned subtraction, so a millis() wrap is handled. A time up to
 * MODBUS_HEALTH_MAX_SKEW_MS before the last stamp (two tasks that read
 * millis() before taking the lock) is out of order, not a wrap: no probe.
 *
 * A zero-initialised modbus_health_t is a valid empty table.
 */

#include <stdbool.h>
#include <stdint.h>
#include "modbus_codec.h"  /* modbus_decode_result_t (hardware-free) */

#ifdef __cplusplus
extern "C" {
#endif

/* Failed requests in a row (NO_REPLY / BAD_REPLY) that take a slave DOWN. */
#define MODBUS_SLAVE_DOWN_AFTER 3u
/* First probe period after a slave went down, and the cap of the doubling. */
#define MODBUS_SLAVE_PROBE_FIRST_MS 10000u
#define MODBUS_SLAVE_PROBE_MAX_MS 300000u
/* Distinct slave IDs tracked; more are logged at init and always polled. */
#define MODBUS_HEALTH_MAX_SLAVES 32u
/* Out-of-order window (see above). */
#define MODBUS_HEALTH_MAX_SKEW_MS 60000u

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
  MODBUS_OUTCOME_LOCAL        /* never reached the bus: not recorded */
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
} modbus_health_transition_t;

typedef struct {
  uint8_t slaveId;
  bool down;
  uint8_t failStreak;          /* NO_REPLY / BAD_REPLY in a row (saturating) */
  uint8_t lastFailCode;        /* error code of the last failed request */
  modbus_outcome_t lastFailKind;
  uint32_t downSinceMs;        /* DOWN: time of the transition */
  uint32_t probeFromMs;        /* DOWN: transition or last probe handed out */
  uint32_t probePeriodMs;      /* DOWN: wait after probeFromMs for the next probe */
} modbus_slave_health_t;

typedef struct {
  modbus_slave_health_t slave[MODBUS_HEALTH_MAX_SLAVES];
  uint8_t slot[256];           /* slave ID -> index + 1; 0 = not tracked */
  uint8_t untrackedBits[32];   /* slave IDs refused because the table was full */
  uint8_t count;               /* tracked slaves */
  uint8_t downCount;           /* tracked slaves DOWN */
  uint16_t untracked;          /* distinct slave IDs not tracked */
  uint32_t generation;         /* +1 on every UP/DOWN transition (wraps) */
} modbus_health_t;

/* Outcome of an eModbus onError code. Exception codes 01-08 and any other
 * code below 0xE0 (only a slave's exception reply carries those) -> REFUSED;
 * TIMEOUT, 0A, 0B, IP_CONNECTION_FAILED -> NO_REPLY; CRC, length, server ID,
 * function code, TCP header and ASCII frame errors, UNDEFINED_ERROR and any
 * unknown code from 0xE0 up -> BAD_REPLY; SUCCESS, INVALID_SERVER, parameter
 * errors, REQUEST_QUEUE_FULL, ILLEGAL_IP_OR_PORT, EMPTY_MESSAGE,
 * BROADCAST_ERROR -> LOCAL. */
modbus_outcome_t modbus_health_classify_error(uint8_t errorCode);

/* Outcome of a reply that reached onData, by its decode result: OK and
 * WRITE_ECHO -> ANSWER; every other result (exception, SHORT, BYTECOUNT,
 * NOT_FINITE, ..., unknown values) -> REFUSED: the slave did answer. */
modbus_outcome_t modbus_health_classify_decode(modbus_decode_result_t result);

/* Short constant name of an eModbus error code for logs ("TIMEOUT",
 * "CRC_ERROR", ...); "EXCEPTION" for other codes below 0xE0, "UNKNOWN" from
 * 0xE0 up. */
const char* modbus_health_error_name(uint8_t errorCode);

/* True if the tag's slave belongs in the table: a Modbus tag that is read
 * (not WRITE_ONLY) with a read function code and a data type that read can
 * decode (modbus_is_read_fc, modbus_read_type_supported). Tags whose reads are
 * refused before the bus never produce an outcome; a slave only they used
 * would stay UP forever and hide an all-down bus. NULL: false. */
bool modbus_health_tag_tracked(const tag_config_t* tag);

/* Empties the table (all slaves forgotten, generation 0). NULL: no-op. */
void modbus_health_reset(modbus_health_t* h);

/* Tracks slaveId (UP). True if tracked (now or already); false if the table
 * is full (counted once per distinct ID in h->untracked) or h is NULL. */
bool modbus_health_add_slave(modbus_health_t* h, uint8_t slaveId);

/* Records the outcome of one request to slaveId at nowMs; failCode is the
 * eModbus error code (ignored for ANSWER / REFUSED). Untracked slaves, LOCAL
 * outcomes and NULL h change nothing. *out (if not NULL) always gets the
 * transition (NO_CHANGE when none). */
void modbus_health_record(modbus_health_t* h, uint8_t slaveId, modbus_outcome_t outcome,
                          uint8_t failCode, uint32_t nowMs, modbus_health_transition_t* out);

/* Decision for one read of slaveId at nowMs: POLL if not tracked or UP;
 * for a DOWN slave PROBE if its period has passed (and the next probe is
 * scheduled a doubled period later: one PROBE per period, other reads get
 * SKIP), else SKIP. NULL h: POLL. */
modbus_poll_t modbus_health_decide(modbus_health_t* h, uint8_t slaveId, uint32_t nowMs);

/* True if slaveId is tracked and DOWN. */
bool modbus_health_is_down(const modbus_health_t* h, uint8_t slaveId);

/* True if at least one slave is tracked, every tracked slave is DOWN and no
 * slave ID went untracked (untracked slaves count as always UP). */
bool modbus_health_all_down(const modbus_health_t* h);

/* Changes on every UP/DOWN transition of any slave; 0 for NULL. */
uint32_t modbus_health_generation(const modbus_health_t* h);

#ifdef __cplusplus
}
#endif

#endif
