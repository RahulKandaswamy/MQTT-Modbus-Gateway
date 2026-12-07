#ifndef MODBUS_CODEC_H
#define MODBUS_CODEC_H

/**
 * @file modbus_codec.h
 * @brief Modbus register codec and read-response decoder (host-tested).
 *
 * Hardware-free (only tag_types.h and the C library), so it is built and
 * tested in `pio test -e native` (test/test_modbus_codec).
 *
 * Word orders, for the 32-bit value 0x11223344 (bytes A B C D):
 *   WORD_ABCD  regs = {0x1122, 0x3344}   big-endian
 *   WORD_CDAB  regs = {0x3344, 0x1122}   word swap (project default)
 *   WORD_BADC  regs = {0x2211, 0x4433}   byte swap
 *   WORD_DCBA  regs = {0x4433, 0x2211}   little-endian
 * FLOAT32 uses the same reordering on the IEEE-754 bit pattern. Reads and
 * writes go through the same helper, so both always use the same order.
 * Any other word_order_t value is an error (false / MODBUS_DECODE_BAD_ORDER),
 * never a silent ABCD; outputs are not written then.
 */

#include <stddef.h>
#include <stdint.h>
#include "tag_types.h"  // hardware-free: keeps this codec unit-testable on the host

/* Longest valid read response as delivered by eModbus (no CRC):
 * [slave][fc][byteCount] + 250 data bytes (125 registers or 2000 coils). */
#define MODBUS_READ_RESPONSE_MAX 253u

/* ------------------------------------------------------------ registers
 * regs always points at 2 registers for the 32-bit functions, 1 for 16-bit.
 * Return false (nothing written) only for an unknown word order. */
bool decode_uint32(const uint16_t* regs, word_order_t order, tag_value_t* value);
bool decode_int32(const uint16_t* regs, word_order_t order, tag_value_t* value);
bool decode_float32(const uint16_t* regs, word_order_t order, tag_value_t* value);

void encode_uint16(const tag_value_t *value, uint16_t *regs);
void encode_int16(const tag_value_t *value, uint16_t *regs);
bool encode_uint32(const tag_value_t *value, word_order_t order, uint16_t *regs);
bool encode_int32(const tag_value_t *value, word_order_t order, uint16_t *regs);
bool encode_float32(const tag_value_t *value, word_order_t order, uint16_t *regs);

/* ------------------------------------------------------------ requests */

/* true for the read function codes 01, 02, 03, 04. A read request must never
 * be sent with any other code: addRequest(fc 06, address, quantity) would
 * write `quantity` into the register. */
bool modbus_is_read_fc(uint8_t fc);

/* true if a write with `fc` carries exactly a value of `type` and `quantity`
 * as modbus_write_request() builds it:
 *   FC05 (single coil):       BOOL, quantity 1
 *   FC06 (single register):   UINT16 / INT16, quantity 1
 *   FC10 (multiple registers): UINT16 / INT16 with quantity 1,
 *                              UINT32 / INT32 / FLOAT32 with quantity 2
 * Anything else (read codes, FC0F, BOOL to a register, a 32-bit value through
 * FC06, a quantity that is not the type's size) is false. */
bool modbus_write_fc_fits(uint8_t fc, tag_type_t type, uint16_t quantity);

/* true if modbus_decode_read() can produce a value of `type` from a read
 * with `fc`: BOOL from 01/02; BOOL, UINT16, INT16, UINT32, INT32, FLOAT32
 * from 03/04. False for STRING, numeric types from 01/02, and any fc that is
 * not a read. Lets the read path refuse such a tag before using the bus. */
bool modbus_read_type_supported(tag_type_t type, uint8_t fc);

/* ------------------------------------------------------------ responses */

typedef enum {
  MODBUS_DECODE_OK = 0,        /* *out holds the value */
  MODBUS_DECODE_WRITE_ECHO,    /* write request (05/06/0F/10) answered with the same fc:
                                  a write result, not a value */
  MODBUS_DECODE_EXCEPTION,     /* fc | 0x80: the slave refused the request */
  MODBUS_DECODE_BAD_FC,        /* request fc is neither a read nor a write, or the reply
                                  fc differs from it (e.g. a write code answering a read) */
  MODBUS_DECODE_BAD_QUANTITY,  /* quantity 0, over the fc limit, or too small for the type */
  MODBUS_DECODE_BAD_TYPE,      /* type not decodable from this fc (STRING, numeric from coils) */
  MODBUS_DECODE_BAD_ORDER,     /* 32-bit type with an unknown word order */
  MODBUS_DECODE_SHORT,         /* frame shorter than its header or than byteCount says */
  MODBUS_DECODE_LONG,          /* bytes after the data byteCount announces */
  MODBUS_DECODE_BYTECOUNT,     /* byteCount does not match the requested quantity */
  MODBUS_DECODE_BAD_PARAM,     /* out NULL, or frame NULL with len > 0 */
  MODBUS_DECODE_NOT_FINITE     /* FLOAT32 is NaN or +/-Inf: not a valid value (meters
                                  send NaN for "no reading"; JSON would publish null) */
} modbus_decode_result_t;

/**
 * Decode the reply to one request into a tag value (reads), or recognise the
 * echo of a write.
 *
 * @param frame     reply bytes without CRC, as eModbus delivers them:
 *                  [slave][fc][byteCount][data...] for FC01-04 (the slave id
 *                  is not checked here; eModbus already matched it). May be
 *                  NULL only when len is 0 (an empty message: SHORT).
 * @param len       number of bytes in frame; must be exactly 3 + byteCount.
 * @param requestFc function code of the request: 01-04 for a read; 05, 06,
 *                  0F, 10 for a write (only the echo is recognised).
 * @param quantity  quantity of the request: coils for FC01/02 (1..2000),
 *                  registers for FC03/04 (1..125). byteCount must be
 *                  ceil(quantity / 8) or quantity * 2. The value is taken
 *                  from the first coil / register(s); 32-bit types need >= 2.
 * @param type      BOOL from any read fc; UINT16/INT16/UINT32/INT32/FLOAT32
 *                  from FC03/04 only.
 * @param order     word order, checked for the 32-bit types only.
 * @param out       written only on MODBUS_DECODE_OK.
 *
 * Checks, in this order: out NULL (or frame NULL with len > 0) -> BAD_PARAM;
 * len < 2 -> SHORT; fc bit 0x80 -> EXCEPTION; write request: reply fc ==
 * requestFc -> WRITE_ECHO, else BAD_FC; read request: reply fc != requestFc,
 * or requestFc not a read -> BAD_FC; BAD_QUANTITY / BAD_TYPE / BAD_ORDER
 * (request vs. type); len < 3 -> SHORT; BYTECOUNT; SHORT / LONG against
 * byteCount; FLOAT32 NaN / Inf -> NOT_FINITE.
 *
 * Values: BOOL from FC01/02 = bit 0 of data byte 0 (first coil); BOOL from
 * FC03/04 = first register != 0; 16-bit = first register (big-endian);
 * 32-bit = first two registers in `order`. FLOAT32 must be finite (checked
 * on the IEEE-754 bits); 0.0, -0.0 and subnormals are valid values.
 */
modbus_decode_result_t modbus_decode_read(const uint8_t* frame, size_t len, uint8_t requestFc,
                                          uint16_t quantity, tag_type_t type, word_order_t order,
                                          tag_value_t* out);

/* Short constant name for logs ("OK", "SHORT", ...); "UNKNOWN" for others. */
const char* modbus_decode_result_name(modbus_decode_result_t r);

#endif
