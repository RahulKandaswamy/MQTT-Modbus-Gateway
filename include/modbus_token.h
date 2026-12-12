#ifndef MODBUS_TOKEN_H
#define MODBUS_TOKEN_H

/**
 * @file modbus_token.h
 * @brief Host-testable eModbus request tokens and reply routing (ISS-009).
 *
 * No Arduino / FreeRTOS dependencies (tested in test/test_modbus_token).
 *
 * The token is the only link between an eModbus request and its reply
 * (onData / onError). It carries the tag ID and the operation:
 *   read   token = tagId                          (top bit clear)
 *   write  token = tagId | MODBUS_TOKEN_WRITE_BIT (top bit set)
 * so a reply to a write can never be taken for a read result. Tag IDs are
 * capped at TAG_ID_MAX (31 bits, tag_types.h; config_parse_tags skips larger
 * ones), so the two never overlap.
 *
 * Reply routing (modbus_reply_route_data / _error), in modbus_service.cpp:
 *   read,  decoded value              -> POST_VALUE    acquisition stores it
 *   read,  anything else              -> POST_FAILURE  acquisition: failure
 *          (exception, rejected reply,                 (temporary or final,
 *          a write echo, a timeout)                    modbus_fail_is_temporary_*)
 *   write, echo of the write (05/06/0F/10, same fc)
 *                                     -> WRITE_CONFIRMED  logged, nothing posted
 *   write, anything else (exception, timeout, a reply with another fc,
 *          a read-shaped reply, a short frame)
 *                                     -> WRITE_FAILED     logged, nothing posted
 * A write posts nothing to acquisition: the tag keeps its read value, valid
 * flag and timestamp, and its pending read is untouched. Slave health
 * (modbus_health_record) counts writes exactly like reads. The write result
 * lines, their limit and the written value: modbus_write_log.h.
 */

#include <stdbool.h>
#include <stdint.h>
#include "modbus_codec.h"       /* modbus_decode_result_t (hardware-free) */
#include "tag_types.h"          /* TAG_ID_MAX */

#ifdef __cplusplus
extern "C" {
#endif

/* Top bit of the token: set for write requests. */
#define MODBUS_TOKEN_WRITE_BIT 0x80000000UL

static_assert((TAG_ID_MAX & MODBUS_TOKEN_WRITE_BIT) == 0,
              "tag IDs must not use the write bit of the eModbus token");
static_assert((TAG_ID_MAX | MODBUS_TOKEN_WRITE_BIT) == 0xFFFFFFFFUL,
              "token = 31-bit tag ID + write bit");

/* Token of a request for tagId: tagId for a read, tagId | write bit for a
 * write. False (nothing written) if tagId > TAG_ID_MAX or token is NULL. */
bool modbus_token_encode(uint32_t tagId, bool isWrite, uint32_t* token);

/* Tag ID carried by a token (write bit removed). */
uint32_t modbus_token_tag_id(uint32_t token);

/* True if the token belongs to a write request. */
bool modbus_token_is_write(uint32_t token);

typedef enum {
  MODBUS_REPLY_POST_VALUE = 0,    /* read: post the decoded value (SYS_OK) */
  MODBUS_REPLY_POST_FAILURE,      /* read: post a failure (kind by the fail helpers) */
  MODBUS_REPLY_WRITE_CONFIRMED,   /* write: the slave echoed it; log, post nothing */
  MODBUS_REPLY_WRITE_FAILED       /* write: refused / no answer / bad reply; log, post nothing */
} modbus_reply_route_t;

/* Route of a reply that reached onData, by the token's operation and the
 * decode result of modbus_decode_read() (called with the tag's function code):
 * read: OK -> POST_VALUE, any other result (WRITE_ECHO included: a read
 * never expects one) -> POST_FAILURE; write: WRITE_ECHO -> WRITE_CONFIRMED,
 * any other result (OK included: a read-shaped reply is no confirmation)
 * -> WRITE_FAILED. */
modbus_reply_route_t modbus_reply_route_data(bool isWrite, modbus_decode_result_t result);

/* Route of an onError call (timeout, exception, bad frame): POST_FAILURE for
 * a read, WRITE_FAILED for a write. */
modbus_reply_route_t modbus_reply_route_error(bool isWrite);

/* True if the route posts a response to acquisition (POST_VALUE /
 * POST_FAILURE); false for the write routes and unknown values. */
bool modbus_reply_route_posts(modbus_reply_route_t route);

#ifdef __cplusplus
}
#endif

#endif
