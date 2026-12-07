#include "modbus_codec.h"

#include <string.h>

/* Modbus limits for one read request (Modbus application protocol 1.1b3). */
#define MODBUS_MAX_READ_BITS 2000u
#define MODBUS_MAX_READ_REGS 125u

static uint16_t swap_bytes(uint16_t v) {
  return (uint16_t)((v << 8) | (v >> 8));
}

static bool is_known_order(word_order_t order) {
  return order == WORD_ABCD || order == WORD_CDAB || order == WORD_BADC || order == WORD_DCBA;
}

/* Two registers in `order` -> 32-bit value 0xAABBCCDD. The one place that knows
 * the read layouts (table in modbus_codec.h). */
static bool regs_to_u32(const uint16_t* regs, word_order_t order, uint32_t* out) {
  uint16_t hi, lo;
  switch (order) {
    case WORD_ABCD: hi = regs[0];             lo = regs[1];             break;
    case WORD_CDAB: hi = regs[1];             lo = regs[0];             break;
    case WORD_BADC: hi = swap_bytes(regs[0]); lo = swap_bytes(regs[1]); break;
    case WORD_DCBA: hi = swap_bytes(regs[1]); lo = swap_bytes(regs[0]); break;
    default: return false;
  }
  *out = ((uint32_t)hi << 16) | lo;
  return true;
}

/* Inverse of regs_to_u32. */
static bool u32_to_regs(uint32_t v, word_order_t order, uint16_t* regs) {
  const uint16_t hi = (uint16_t)(v >> 16);
  const uint16_t lo = (uint16_t)v;
  switch (order) {
    case WORD_ABCD: regs[0] = hi;             regs[1] = lo;             break;
    case WORD_CDAB: regs[0] = lo;             regs[1] = hi;             break;
    case WORD_BADC: regs[0] = swap_bytes(hi); regs[1] = swap_bytes(lo); break;
    case WORD_DCBA: regs[0] = swap_bytes(lo); regs[1] = swap_bytes(hi); break;
    default: return false;
  }
  return true;
}

/* ------------------------------------------------------------ registers */

bool decode_uint32(const uint16_t* regs, word_order_t order, tag_value_t* value) {
  uint32_t data;
  if (!regs_to_u32(regs, order, &data)) return false;
  value->u32v = data;
  return true;
}

bool decode_int32(const uint16_t* regs, word_order_t order, tag_value_t* value) {
  uint32_t data;
  if (!regs_to_u32(regs, order, &data)) return false;
  value->i32v = (int32_t)data;
  return true;
}

bool decode_float32(const uint16_t* regs, word_order_t order, tag_value_t* value) {
  uint32_t data;
  if (!regs_to_u32(regs, order, &data)) return false;
  float f;
  static_assert(sizeof(f) == sizeof(data), "float must be 32-bit IEEE-754");
  memcpy(&f, &data, sizeof(f));
  value->f32v = f;
  return true;
}

void encode_uint16(const tag_value_t *value, uint16_t *regs) {
  regs[0] = value->u16v;
}

void encode_int16(const tag_value_t *value, uint16_t *regs) {
  regs[0] = (uint16_t)value->i16v;
}

bool encode_uint32(const tag_value_t *value, word_order_t order, uint16_t *regs) {
  return u32_to_regs(value->u32v, order, regs);
}

bool encode_int32(const tag_value_t *value, word_order_t order, uint16_t *regs) {
  return u32_to_regs((uint32_t)value->i32v, order, regs);
}

bool encode_float32(const tag_value_t *value, word_order_t order, uint16_t *regs) {
  uint32_t bits;
  const float f = value->f32v;
  memcpy(&bits, &f, sizeof(bits));
  return u32_to_regs(bits, order, regs);
}

/* ------------------------------------------------------------ requests */

static bool is_write_fc(uint8_t fc) {
  return fc == 0x05 || fc == 0x06 || fc == 0x0F || fc == 0x10;
}

static bool is_bit_read_fc(uint8_t fc) { return fc == 0x01 || fc == 0x02; }
static bool is_reg_read_fc(uint8_t fc) { return fc == 0x03 || fc == 0x04; }

bool modbus_is_read_fc(uint8_t fc) {
  return is_bit_read_fc(fc) || is_reg_read_fc(fc);
}

/* Registers a type needs from FC03/04; 0 = not decodable from registers. */
static uint16_t regs_needed(tag_type_t type) {
  switch (type) {
    case TAG_BOOL:
    case TAG_UINT16:
    case TAG_INT16:
      return 1;
    case TAG_UINT32:
    case TAG_INT32:
    case TAG_FLOAT32:
      return 2;
    default:
      return 0;  // TAG_STRING and anything unknown
  }
}

bool modbus_write_fc_fits(uint8_t fc, tag_type_t type, uint16_t quantity) {
  switch (fc) {
    case 0x05:
      return type == TAG_BOOL && quantity == 1;
    case 0x06:
      return (type == TAG_UINT16 || type == TAG_INT16) && quantity == 1;
    case 0x10:
      // BOOL is not encoded into a register by the write path.
      return type != TAG_BOOL && regs_needed(type) != 0 && quantity == regs_needed(type);
    default:
      return false;  // read codes, FC0F (not implemented), anything else
  }
}

bool modbus_read_type_supported(tag_type_t type, uint8_t fc) {
  if (is_bit_read_fc(fc)) return type == TAG_BOOL;
  if (is_reg_read_fc(fc)) return regs_needed(type) != 0;
  return false;
}

/* IEEE-754 single: exponent all ones = Inf or NaN. Checked on the bits, so
 * it holds whatever the compiler's floating-point options are. */
static bool float_bits_finite(uint32_t bits) {
  return ((bits >> 23) & 0xFFu) != 0xFFu;
}

/* ------------------------------------------------------------ responses */

/* Request vs. type checks (independent of the frame contents). */
static modbus_decode_result_t check_request(uint8_t fc, uint16_t quantity, tag_type_t type,
                                            word_order_t order) {
  const uint16_t maxQty = is_bit_read_fc(fc) ? MODBUS_MAX_READ_BITS : MODBUS_MAX_READ_REGS;
  if (quantity == 0 || quantity > maxQty) return MODBUS_DECODE_BAD_QUANTITY;
  if (!modbus_read_type_supported(type, fc)) return MODBUS_DECODE_BAD_TYPE;
  if (is_bit_read_fc(fc)) return MODBUS_DECODE_OK;
  const uint16_t need = regs_needed(type);
  if (quantity < need) return MODBUS_DECODE_BAD_QUANTITY;
  if (need == 2 && !is_known_order(order)) return MODBUS_DECODE_BAD_ORDER;
  return MODBUS_DECODE_OK;
}

modbus_decode_result_t modbus_decode_read(const uint8_t* frame, size_t len, uint8_t requestFc,
                                          uint16_t quantity, tag_type_t type, word_order_t order,
                                          tag_value_t* out) {
  // An empty eModbus message may have no buffer (NULL with len 0): SHORT.
  if (out == NULL || (frame == NULL && len > 0)) return MODBUS_DECODE_BAD_PARAM;
  if (len < 2) return MODBUS_DECODE_SHORT;

  const uint8_t fc = frame[1];
  if (fc & 0x80) return MODBUS_DECODE_EXCEPTION;
  // A write reply is an echo only for a write request with the same code; a
  // write code answering a read is a wrong reply (BAD_FC below).
  if (is_write_fc(requestFc))
    return fc == requestFc ? MODBUS_DECODE_WRITE_ECHO : MODBUS_DECODE_BAD_FC;
  if (!modbus_is_read_fc(requestFc) || fc != requestFc)
    return MODBUS_DECODE_BAD_FC;

  const modbus_decode_result_t req = check_request(fc, quantity, type, order);
  if (req != MODBUS_DECODE_OK) return req;

  if (len < 3) return MODBUS_DECODE_SHORT;
  const size_t byteCount = frame[2];
  // Quantity is range-checked above, so both fit in the 8-bit byteCount.
  const size_t expected = is_bit_read_fc(fc) ? ((size_t)quantity + 7u) / 8u
                                             : (size_t)quantity * 2u;
  if (byteCount != expected) return MODBUS_DECODE_BYTECOUNT;
  if (len < 3 + byteCount) return MODBUS_DECODE_SHORT;
  if (len > 3 + byteCount) return MODBUS_DECODE_LONG;

  const uint8_t* data = frame + 3;
  tag_value_t v;
  memset(&v, 0, sizeof(v));

  if (is_bit_read_fc(fc)) {
    v.bv = (data[0] & 0x01) != 0;  // first coil = bit 0 of the first byte
    *out = v;
    return MODBUS_DECODE_OK;
  }

  // check_request() guaranteed quantity >= regs_needed(type) and byteCount
  // == quantity * 2, so the registers read below are inside the frame.
  uint16_t regs[2];
  regs[0] = (uint16_t)(((uint16_t)data[0] << 8) | data[1]);
  regs[1] = regs_needed(type) == 2 ? (uint16_t)(((uint16_t)data[2] << 8) | data[3]) : 0;

  switch (type) {
    case TAG_BOOL:    v.bv = regs[0] != 0; break;
    case TAG_UINT16:  v.u16v = regs[0]; break;
    case TAG_INT16:   v.i16v = (int16_t)regs[0]; break;
    case TAG_UINT32:  if (!decode_uint32(regs, order, &v)) return MODBUS_DECODE_BAD_ORDER; break;
    case TAG_INT32:   if (!decode_int32(regs, order, &v)) return MODBUS_DECODE_BAD_ORDER; break;
    case TAG_FLOAT32: {
      uint32_t bits;
      if (!regs_to_u32(regs, order, &bits)) return MODBUS_DECODE_BAD_ORDER;
      // NaN / Inf is "no reading" on many meters, not a value (and JSON
      // would publish it as null marked good).
      if (!float_bits_finite(bits)) return MODBUS_DECODE_NOT_FINITE;
      if (!decode_float32(regs, order, &v)) return MODBUS_DECODE_BAD_ORDER;
      break;
    }
    default:          return MODBUS_DECODE_BAD_TYPE;  // unreachable: check_request()
  }
  *out = v;
  return MODBUS_DECODE_OK;
}

const char* modbus_decode_result_name(modbus_decode_result_t r) {
  switch (r) {
    case MODBUS_DECODE_OK:           return "OK";
    case MODBUS_DECODE_WRITE_ECHO:   return "WRITE_ECHO";
    case MODBUS_DECODE_EXCEPTION:    return "EXCEPTION";
    case MODBUS_DECODE_BAD_FC:       return "BAD_FC";
    case MODBUS_DECODE_BAD_QUANTITY: return "BAD_QUANTITY";
    case MODBUS_DECODE_BAD_TYPE:     return "BAD_TYPE";
    case MODBUS_DECODE_BAD_ORDER:    return "BAD_ORDER";
    case MODBUS_DECODE_SHORT:        return "SHORT";
    case MODBUS_DECODE_LONG:         return "LONG";
    case MODBUS_DECODE_BYTECOUNT:    return "BYTECOUNT";
    case MODBUS_DECODE_NOT_FINITE:   return "NOT_FINITE";
    case MODBUS_DECODE_BAD_PARAM:    return "BAD_PARAM";
  }
  return "UNKNOWN";
}
