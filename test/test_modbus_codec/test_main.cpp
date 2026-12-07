// Host-side unit tests for the Modbus register codec and the read-response
// decoder (ISS-007, ISS-008, ISS-009 write echoes).
// Run with:  pio test -e native -f test_modbus_codec

#include <string.h>
#include <unity.h>

#include "modbus_codec.h"

// Reference value 0x11223344 laid out in every Modbus word/byte order.
static const uint32_t REF = 0x11223344UL;
static const uint16_t REGS_ABCD[2] = {0x1122, 0x3344};
static const uint16_t REGS_CDAB[2] = {0x3344, 0x1122};
static const uint16_t REGS_BADC[2] = {0x2211, 0x4433};
static const uint16_t REGS_DCBA[2] = {0x4433, 0x2211};

static const word_order_t ORDERS[4] = {WORD_ABCD, WORD_CDAB, WORD_BADC, WORD_DCBA};
static const word_order_t BAD_ORDER = (word_order_t)99;

// One reference vector in all four orders (index = position in ORDERS).
typedef struct {
  uint32_t bits;
  uint16_t regs[4][2];
} vector32_t;

static const vector32_t VEC_REF = {
    0x11223344UL,
    {{0x1122, 0x3344}, {0x3344, 0x1122}, {0x2211, 0x4433}, {0x4433, 0x2211}}};
static const vector32_t VEC_MINUS2 = {  // int32 -2
    0xFFFFFFFEUL,
    {{0xFFFF, 0xFFFE}, {0xFFFE, 0xFFFF}, {0xFFFF, 0xFEFF}, {0xFEFF, 0xFFFF}}};
static const vector32_t VEC_25F = {  // float 25.0f = 0x41C80000
    0x41C80000UL,
    {{0x41C8, 0x0000}, {0x0000, 0x41C8}, {0xC841, 0x0000}, {0x0000, 0xC841}}};

static tag_value_t value_u32(uint32_t v) {
  tag_value_t t;
  memset(&t, 0, sizeof(t));
  t.u32v = v;
  return t;
}

// Builds a read response [slave=1][fc][byteCount][regs big-endian] into buf.
static size_t reg_frame(uint8_t fc, const uint16_t* regs, uint8_t n, uint8_t* buf) {
  buf[0] = 0x01;
  buf[1] = fc;
  buf[2] = (uint8_t)(n * 2);
  for (uint8_t i = 0; i < n; i++) {
    buf[3 + 2 * i] = (uint8_t)(regs[i] >> 8);
    buf[4 + 2 * i] = (uint8_t)regs[i];
  }
  return 3u + 2u * n;
}

// Fills out with a sentinel so "not written" can be checked.
static void poison(tag_value_t* v) { memset(v, 0xA5, sizeof(*v)); }

static void assert_untouched(const tag_value_t* v) {
  tag_value_t ref;
  poison(&ref);
  TEST_ASSERT_EQUAL_MEMORY(&ref, v, sizeof(ref));
}

// Decodes and asserts the result; on error also asserts out was not written.
static tag_value_t decode_expect(modbus_decode_result_t expected, const uint8_t* frame, size_t len,
                                 uint8_t fc, uint16_t qty, tag_type_t type, word_order_t order) {
  tag_value_t out;
  poison(&out);
  modbus_decode_result_t r = modbus_decode_read(frame, len, fc, qty, type, order, &out);
  TEST_ASSERT_EQUAL_STRING(modbus_decode_result_name(expected), modbus_decode_result_name(r));
  if (expected != MODBUS_DECODE_OK) assert_untouched(&out);
  return out;
}

void setUp(void) {}
void tearDown(void) {}

// ---------------------------------------------------------------- 16-bit

void test_encode_uint16(void) {
  tag_value_t v;
  memset(&v, 0, sizeof(v));
  v.u16v = 0xBEEF;
  uint16_t regs[2] = {0, 0};
  encode_uint16(&v, regs);
  TEST_ASSERT_EQUAL_HEX16(0xBEEF, regs[0]);
}

void test_encode_int16_negative(void) {
  tag_value_t v;
  memset(&v, 0, sizeof(v));
  v.i16v = -2;
  uint16_t regs[2] = {0, 0};
  encode_int16(&v, regs);
  TEST_ASSERT_EQUAL_HEX16(0xFFFE, regs[0]);
}

// ---------------------------------------------------------------- 32-bit decode

void test_decode_uint32_abcd(void) {
  tag_value_t v;
  TEST_ASSERT_TRUE(decode_uint32(REGS_ABCD, WORD_ABCD, &v));
  TEST_ASSERT_EQUAL_HEX32(REF, v.u32v);
}

void test_decode_uint32_cdab(void) {
  tag_value_t v;
  TEST_ASSERT_TRUE(decode_uint32(REGS_CDAB, WORD_CDAB, &v));
  TEST_ASSERT_EQUAL_HEX32(REF, v.u32v);
}

void test_decode_int32_negative_abcd(void) {
  const uint16_t regs[2] = {0xFFFF, 0xFFFE};
  tag_value_t v;
  TEST_ASSERT_TRUE(decode_int32(regs, WORD_ABCD, &v));
  TEST_ASSERT_EQUAL_INT32(-2, v.i32v);
}

void test_decode_int32_negative_cdab(void) {
  const uint16_t regs[2] = {0xFFFE, 0xFFFF};
  tag_value_t v;
  TEST_ASSERT_TRUE(decode_int32(regs, WORD_CDAB, &v));
  TEST_ASSERT_EQUAL_INT32(-2, v.i32v);
}

// Were TEST_IGNOREd until ISS-007: BADC / DCBA fell back to ABCD.
void test_decode_uint32_badc(void) {
  tag_value_t v;
  TEST_ASSERT_TRUE(decode_uint32(REGS_BADC, WORD_BADC, &v));
  TEST_ASSERT_EQUAL_HEX32(REF, v.u32v);
}

void test_decode_uint32_dcba(void) {
  tag_value_t v;
  TEST_ASSERT_TRUE(decode_uint32(REGS_DCBA, WORD_DCBA, &v));
  TEST_ASSERT_EQUAL_HEX32(REF, v.u32v);
}

void test_decode_int32_minus2_all_orders(void) {
  for (int i = 0; i < 4; i++) {
    tag_value_t v;
    TEST_ASSERT_TRUE(decode_int32(VEC_MINUS2.regs[i], ORDERS[i], &v));
    TEST_ASSERT_EQUAL_INT32(-2, v.i32v);
  }
}

void test_decode_float32_all_orders(void) {
  for (int i = 0; i < 4; i++) {
    tag_value_t v;
    TEST_ASSERT_TRUE(decode_float32(VEC_25F.regs[i], ORDERS[i], &v));
    TEST_ASSERT_EQUAL_FLOAT(25.0f, v.f32v);
  }
}

void test_decode_32bit_unknown_order_fails_untouched(void) {
  tag_value_t v;
  poison(&v);
  TEST_ASSERT_FALSE(decode_uint32(REGS_ABCD, BAD_ORDER, &v));
  TEST_ASSERT_FALSE(decode_int32(REGS_ABCD, BAD_ORDER, &v));
  TEST_ASSERT_FALSE(decode_float32(REGS_ABCD, BAD_ORDER, &v));
  assert_untouched(&v);
}

// ---------------------------------------------------------------- 32-bit encode

void test_encode_uint32_abcd(void) {
  tag_value_t v = value_u32(REF);
  uint16_t regs[2] = {0, 0};
  TEST_ASSERT_TRUE(encode_uint32(&v, WORD_ABCD, regs));
  TEST_ASSERT_EQUAL_HEX16_ARRAY(REGS_ABCD, regs, 2);
}

void test_encode_uint32_cdab(void) {
  tag_value_t v = value_u32(REF);
  uint16_t regs[2] = {0, 0};
  TEST_ASSERT_TRUE(encode_uint32(&v, WORD_CDAB, regs));
  TEST_ASSERT_EQUAL_HEX16_ARRAY(REGS_CDAB, regs, 2);
}

void test_encode_uint32_all_orders(void) {
  for (int i = 0; i < 4; i++) {
    tag_value_t v = value_u32(VEC_REF.bits);
    uint16_t regs[2] = {0, 0};
    TEST_ASSERT_TRUE(encode_uint32(&v, ORDERS[i], regs));
    TEST_ASSERT_EQUAL_HEX16_ARRAY(VEC_REF.regs[i], regs, 2);
  }
}

void test_encode_int32_minus2_all_orders(void) {
  for (int i = 0; i < 4; i++) {
    tag_value_t v;
    memset(&v, 0, sizeof(v));
    v.i32v = -2;
    uint16_t regs[2] = {0, 0};
    TEST_ASSERT_TRUE(encode_int32(&v, ORDERS[i], regs));
    TEST_ASSERT_EQUAL_HEX16_ARRAY(VEC_MINUS2.regs[i], regs, 2);
  }
}

void test_encode_float32_all_orders(void) {
  for (int i = 0; i < 4; i++) {
    tag_value_t v;
    memset(&v, 0, sizeof(v));
    v.f32v = 25.0f;
    uint16_t regs[2] = {0, 0};
    TEST_ASSERT_TRUE(encode_float32(&v, ORDERS[i], regs));
    TEST_ASSERT_EQUAL_HEX16_ARRAY(VEC_25F.regs[i], regs, 2);
  }
}

void test_encode_32bit_unknown_order_fails_untouched(void) {
  tag_value_t v = value_u32(REF);
  uint16_t regs[2] = {0xA5A5, 0xA5A5};
  TEST_ASSERT_FALSE(encode_uint32(&v, BAD_ORDER, regs));
  TEST_ASSERT_FALSE(encode_int32(&v, BAD_ORDER, regs));
  TEST_ASSERT_FALSE(encode_float32(&v, BAD_ORDER, regs));
  TEST_ASSERT_EQUAL_HEX16(0xA5A5, regs[0]);
  TEST_ASSERT_EQUAL_HEX16(0xA5A5, regs[1]);
}

void test_encode_int32_round_trip(void) {
  for (int i = 0; i < 4; i++) {
    tag_value_t in;
    memset(&in, 0, sizeof(in));
    in.i32v = -123456789;
    uint16_t regs[2] = {0, 0};
    tag_value_t out;
    TEST_ASSERT_TRUE(encode_int32(&in, ORDERS[i], regs));
    TEST_ASSERT_TRUE(decode_int32(regs, ORDERS[i], &out));
    TEST_ASSERT_EQUAL_INT32(in.i32v, out.i32v);
  }
}

void test_encode_float32_abcd(void) {
  tag_value_t v;
  memset(&v, 0, sizeof(v));
  v.f32v = 1.5f;  // IEEE-754: 0x3FC00000
  uint16_t regs[2] = {0, 0};
  TEST_ASSERT_TRUE(encode_float32(&v, WORD_ABCD, regs));
  TEST_ASSERT_EQUAL_HEX16(0x3FC0, regs[0]);
  TEST_ASSERT_EQUAL_HEX16(0x0000, regs[1]);
}

void test_encode_float32_cdab(void) {
  tag_value_t v;
  memset(&v, 0, sizeof(v));
  v.f32v = 1.5f;
  uint16_t regs[2] = {0, 0};
  TEST_ASSERT_TRUE(encode_float32(&v, WORD_CDAB, regs));
  TEST_ASSERT_EQUAL_HEX16(0x0000, regs[0]);
  TEST_ASSERT_EQUAL_HEX16(0x3FC0, regs[1]);
}

// ---------------------------------------------------------------- read frames: values

void test_read_uint32_all_orders(void) {
  for (int i = 0; i < 4; i++) {
    uint8_t f[16];
    size_t n = reg_frame(0x03, VEC_REF.regs[i], 2, f);
    tag_value_t v = decode_expect(MODBUS_DECODE_OK, f, n, 0x03, 2, TAG_UINT32, ORDERS[i]);
    TEST_ASSERT_EQUAL_HEX32(REF, v.u32v);
  }
}

void test_read_int32_minus2_all_orders(void) {
  for (int i = 0; i < 4; i++) {
    uint8_t f[16];
    size_t n = reg_frame(0x04, VEC_MINUS2.regs[i], 2, f);
    tag_value_t v = decode_expect(MODBUS_DECODE_OK, f, n, 0x04, 2, TAG_INT32, ORDERS[i]);
    TEST_ASSERT_EQUAL_INT32(-2, v.i32v);
  }
}

void test_read_float32_all_orders(void) {
  for (int i = 0; i < 4; i++) {
    uint8_t f[16];
    size_t n = reg_frame(0x03, VEC_25F.regs[i], 2, f);
    tag_value_t v = decode_expect(MODBUS_DECODE_OK, f, n, 0x03, 2, TAG_FLOAT32, ORDERS[i]);
    TEST_ASSERT_EQUAL_FLOAT(25.0f, v.f32v);
  }
}

// ISS-007 regression: a CDAB float (project default) used to be read as ABCD.
void test_read_float32_cdab_literal_frame(void) {
  const uint8_t f[] = {0x01, 0x03, 0x04, 0x00, 0x00, 0x41, 0xC8};
  tag_value_t v = decode_expect(MODBUS_DECODE_OK, f, sizeof(f), 0x03, 2, TAG_FLOAT32, WORD_CDAB);
  TEST_ASSERT_EQUAL_FLOAT(25.0f, v.f32v);
}

void test_read_32bit_round_trip_all_types_orders(void) {
  for (int i = 0; i < 4; i++) {
    tag_value_t in;
    uint16_t regs[2];
    uint8_t f[16];
    size_t n;
    tag_value_t out;

    in = value_u32(0xDEADBEEFUL);
    TEST_ASSERT_TRUE(encode_uint32(&in, ORDERS[i], regs));
    n = reg_frame(0x03, regs, 2, f);
    out = decode_expect(MODBUS_DECODE_OK, f, n, 0x03, 2, TAG_UINT32, ORDERS[i]);
    TEST_ASSERT_EQUAL_HEX32(0xDEADBEEFUL, out.u32v);

    memset(&in, 0, sizeof(in));
    in.i32v = -123456789;
    TEST_ASSERT_TRUE(encode_int32(&in, ORDERS[i], regs));
    n = reg_frame(0x03, regs, 2, f);
    out = decode_expect(MODBUS_DECODE_OK, f, n, 0x03, 2, TAG_INT32, ORDERS[i]);
    TEST_ASSERT_EQUAL_INT32(-123456789, out.i32v);

    memset(&in, 0, sizeof(in));
    in.f32v = -1234.5678f;
    TEST_ASSERT_TRUE(encode_float32(&in, ORDERS[i], regs));
    n = reg_frame(0x03, regs, 2, f);
    out = decode_expect(MODBUS_DECODE_OK, f, n, 0x03, 2, TAG_FLOAT32, ORDERS[i]);
    TEST_ASSERT_EQUAL_FLOAT(-1234.5678f, out.f32v);
  }
}

void test_read_uint16_0x8000(void) {
  const uint8_t f[] = {0x01, 0x03, 0x02, 0x80, 0x00};
  tag_value_t v = decode_expect(MODBUS_DECODE_OK, f, sizeof(f), 0x03, 1, TAG_UINT16, WORD_CDAB);
  TEST_ASSERT_EQUAL_UINT16(0x8000, v.u16v);
}

void test_read_int16_0x8000_is_min(void) {
  const uint8_t f[] = {0x01, 0x04, 0x02, 0x80, 0x00};
  tag_value_t v = decode_expect(MODBUS_DECODE_OK, f, sizeof(f), 0x04, 1, TAG_INT16, WORD_CDAB);
  TEST_ASSERT_EQUAL_INT16(-32768, v.i16v);
}

void test_read_int16_minus2(void) {
  const uint8_t f[] = {0x01, 0x03, 0x02, 0xFF, 0xFE};
  tag_value_t v = decode_expect(MODBUS_DECODE_OK, f, sizeof(f), 0x03, 1, TAG_INT16, WORD_CDAB);
  TEST_ASSERT_EQUAL_INT16(-2, v.i16v);
}

void test_read_16bit_ignores_unknown_order(void) {
  const uint8_t f[] = {0x01, 0x03, 0x02, 0x12, 0x34};
  tag_value_t v = decode_expect(MODBUS_DECODE_OK, f, sizeof(f), 0x03, 1, TAG_UINT16, BAD_ORDER);
  TEST_ASSERT_EQUAL_HEX16(0x1234, v.u16v);
}

void test_read_uint16_extra_registers_uses_first(void) {
  const uint8_t f[] = {0x01, 0x03, 0x04, 0x12, 0x34, 0x56, 0x78};
  tag_value_t v = decode_expect(MODBUS_DECODE_OK, f, sizeof(f), 0x03, 2, TAG_UINT16, WORD_CDAB);
  TEST_ASSERT_EQUAL_HEX16(0x1234, v.u16v);
}

void test_read_bool_fc01_bit_set(void) {
  const uint8_t f[] = {0x01, 0x01, 0x01, 0x01};
  tag_value_t v = decode_expect(MODBUS_DECODE_OK, f, sizeof(f), 0x01, 1, TAG_BOOL, WORD_CDAB);
  TEST_ASSERT_TRUE(v.bv);
}

void test_read_bool_fc01_bit_clear(void) {
  const uint8_t f[] = {0x01, 0x01, 0x01, 0x00};
  tag_value_t v = decode_expect(MODBUS_DECODE_OK, f, sizeof(f), 0x01, 1, TAG_BOOL, WORD_CDAB);
  TEST_ASSERT_FALSE(v.bv);
}

void test_read_bool_fc01_other_bits_ignored(void) {
  const uint8_t f[] = {0x01, 0x01, 0x01, 0xFE};
  tag_value_t v = decode_expect(MODBUS_DECODE_OK, f, sizeof(f), 0x01, 1, TAG_BOOL, WORD_CDAB);
  TEST_ASSERT_FALSE(v.bv);
}

void test_read_bool_fc02_bit_set(void) {
  const uint8_t f[] = {0x01, 0x02, 0x01, 0x03};
  tag_value_t v = decode_expect(MODBUS_DECODE_OK, f, sizeof(f), 0x02, 1, TAG_BOOL, WORD_CDAB);
  TEST_ASSERT_TRUE(v.bv);
}

void test_read_bool_fc01_nine_coils_two_bytes(void) {
  const uint8_t f[] = {0x01, 0x01, 0x02, 0x01, 0x01};
  tag_value_t v = decode_expect(MODBUS_DECODE_OK, f, sizeof(f), 0x01, 9, TAG_BOOL, WORD_CDAB);
  TEST_ASSERT_TRUE(v.bv);
}

void test_read_bool_fc03_zero_is_false(void) {
  const uint8_t f[] = {0x01, 0x03, 0x02, 0x00, 0x00};
  tag_value_t v = decode_expect(MODBUS_DECODE_OK, f, sizeof(f), 0x03, 1, TAG_BOOL, WORD_CDAB);
  TEST_ASSERT_FALSE(v.bv);
}

// ISS-008 regression: the old code took bit 0 of the high byte (0x0001 -> false).
void test_read_bool_fc03_0x0001_is_true(void) {
  const uint8_t f[] = {0x01, 0x03, 0x02, 0x00, 0x01};
  tag_value_t v = decode_expect(MODBUS_DECODE_OK, f, sizeof(f), 0x03, 1, TAG_BOOL, WORD_CDAB);
  TEST_ASSERT_TRUE(v.bv);
}

void test_read_bool_fc04_0x0100_is_true(void) {
  const uint8_t f[] = {0x01, 0x04, 0x02, 0x01, 0x00};
  tag_value_t v = decode_expect(MODBUS_DECODE_OK, f, sizeof(f), 0x04, 1, TAG_BOOL, WORD_CDAB);
  TEST_ASSERT_TRUE(v.bv);
}

void test_read_max_register_frame(void) {
  uint8_t f[MODBUS_READ_RESPONSE_MAX];
  memset(f, 0, sizeof(f));
  f[0] = 0x01;
  f[1] = 0x03;
  f[2] = 250;
  f[3] = 0xAB;
  f[4] = 0xCD;
  tag_value_t v = decode_expect(MODBUS_DECODE_OK, f, sizeof(f), 0x03, 125, TAG_UINT16, WORD_CDAB);
  TEST_ASSERT_EQUAL_HEX16(0xABCD, v.u16v);
}

void test_read_max_coil_frame(void) {
  uint8_t f[MODBUS_READ_RESPONSE_MAX];
  memset(f, 0, sizeof(f));
  f[0] = 0x01;
  f[1] = 0x01;
  f[2] = 250;
  f[3] = 0x01;
  tag_value_t v = decode_expect(MODBUS_DECODE_OK, f, sizeof(f), 0x01, 2000, TAG_BOOL, WORD_CDAB);
  TEST_ASSERT_TRUE(v.bv);
}

// ---------------------------------------------------------------- read frames: errors

void test_read_empty_frame_short(void) {
  const uint8_t f[1] = {0};
  decode_expect(MODBUS_DECODE_SHORT, f, 0, 0x03, 1, TAG_UINT16, WORD_CDAB);
}

void test_read_one_byte_short(void) {
  const uint8_t f[] = {0x01};
  decode_expect(MODBUS_DECODE_SHORT, f, sizeof(f), 0x03, 1, TAG_UINT16, WORD_CDAB);
}

void test_read_two_bytes_short(void) {
  const uint8_t f[] = {0x01, 0x03};
  decode_expect(MODBUS_DECODE_SHORT, f, sizeof(f), 0x03, 1, TAG_UINT16, WORD_CDAB);
}

void test_read_exception_frame(void) {
  const uint8_t f[] = {0x01, 0x83, 0x02};
  decode_expect(MODBUS_DECODE_EXCEPTION, f, sizeof(f), 0x03, 1, TAG_UINT16, WORD_CDAB);
}

void test_read_exception_two_bytes(void) {
  const uint8_t f[] = {0x01, 0x81};
  decode_expect(MODBUS_DECODE_EXCEPTION, f, sizeof(f), 0x01, 1, TAG_BOOL, WORD_CDAB);
}

// ISS-009 (part): write echoes are not values, whatever the tag's settings.
void test_read_write_echo_fc05(void) {
  const uint8_t f[] = {0x01, 0x05, 0x00, 0x10, 0xFF, 0x00};
  decode_expect(MODBUS_DECODE_WRITE_ECHO, f, sizeof(f), 0x05, 1, TAG_BOOL, WORD_CDAB);
}

void test_read_write_echo_fc06(void) {
  const uint8_t f[] = {0x01, 0x06, 0x00, 0x10, 0x12, 0x34};
  decode_expect(MODBUS_DECODE_WRITE_ECHO, f, sizeof(f), 0x06, 1, TAG_UINT16, WORD_CDAB);
}

void test_read_write_echo_fc0f(void) {
  const uint8_t f[] = {0x01, 0x0F, 0x00, 0x10, 0x00, 0x01};
  decode_expect(MODBUS_DECODE_WRITE_ECHO, f, sizeof(f), 0x0F, 1, TAG_BOOL, WORD_CDAB);
}

void test_read_write_echo_fc10(void) {
  const uint8_t f[] = {0x01, 0x10, 0x00, 0x10, 0x00, 0x02};
  decode_expect(MODBUS_DECODE_WRITE_ECHO, f, sizeof(f), 0x10, 2, TAG_FLOAT32, WORD_CDAB);
}

void test_read_write_echo_short_frame(void) {
  const uint8_t f[] = {0x01, 0x06};
  decode_expect(MODBUS_DECODE_WRITE_ECHO, f, sizeof(f), 0x06, 1, TAG_UINT16, WORD_CDAB);
}

// A write code answering a read request is a wrong reply, not an echo.
void test_read_write_fc_reply_to_read_is_bad_fc(void) {
  const uint8_t f[] = {0x01, 0x06, 0x00, 0x10, 0x12, 0x34};
  decode_expect(MODBUS_DECODE_BAD_FC, f, sizeof(f), 0x03, 1, TAG_UINT16, WORD_CDAB);
  const uint8_t c[] = {0x01, 0x05, 0x00, 0x10, 0xFF, 0x00};
  decode_expect(MODBUS_DECODE_BAD_FC, c, sizeof(c), 0x01, 1, TAG_BOOL, WORD_CDAB);
}

void test_read_write_request_other_fc_reply_is_bad_fc(void) {
  const uint8_t f[] = {0x01, 0x10, 0x00, 0x10, 0x00, 0x01};  // FC10 reply to an FC06 write
  decode_expect(MODBUS_DECODE_BAD_FC, f, sizeof(f), 0x06, 1, TAG_UINT16, WORD_CDAB);
  const uint8_t r[] = {0x01, 0x03, 0x02, 0x12, 0x34};  // read reply to an FC06 write
  decode_expect(MODBUS_DECODE_BAD_FC, r, sizeof(r), 0x06, 1, TAG_UINT16, WORD_CDAB);
}

void test_read_fc_mismatch(void) {
  const uint8_t f[] = {0x01, 0x04, 0x02, 0x12, 0x34};
  decode_expect(MODBUS_DECODE_BAD_FC, f, sizeof(f), 0x03, 1, TAG_UINT16, WORD_CDAB);
}

void test_read_request_fc_not_a_read(void) {
  const uint8_t f[] = {0x01, 0x2B, 0x02, 0x12, 0x34};
  decode_expect(MODBUS_DECODE_BAD_FC, f, sizeof(f), 0x2B, 1, TAG_UINT16, WORD_CDAB);
}

void test_read_bytecount_larger_than_expected(void) {
  const uint8_t f[] = {0x01, 0x03, 0x04, 0x12, 0x34, 0x56, 0x78};
  decode_expect(MODBUS_DECODE_BYTECOUNT, f, sizeof(f), 0x03, 1, TAG_UINT16, WORD_CDAB);
}

void test_read_bytecount_smaller_than_expected(void) {
  const uint8_t f[] = {0x01, 0x03, 0x02, 0x12, 0x34};
  decode_expect(MODBUS_DECODE_BYTECOUNT, f, sizeof(f), 0x03, 2, TAG_UINT32, WORD_CDAB);
}

void test_read_coil_bytecount_mismatch(void) {
  const uint8_t f[] = {0x01, 0x01, 0x02, 0x01, 0x00};
  decode_expect(MODBUS_DECODE_BYTECOUNT, f, sizeof(f), 0x01, 1, TAG_BOOL, WORD_CDAB);
}

void test_read_truncated_data(void) {
  const uint8_t f[] = {0x01, 0x03, 0x04, 0x12, 0x34};  // byteCount 4, only 2 bytes
  decode_expect(MODBUS_DECODE_SHORT, f, sizeof(f), 0x03, 2, TAG_UINT32, WORD_CDAB);
}

void test_read_header_only(void) {
  const uint8_t f[] = {0x01, 0x03, 0x02};
  decode_expect(MODBUS_DECODE_SHORT, f, sizeof(f), 0x03, 1, TAG_UINT16, WORD_CDAB);
}

void test_read_coil_no_data_byte(void) {
  const uint8_t f[] = {0x01, 0x01, 0x01};
  decode_expect(MODBUS_DECODE_SHORT, f, sizeof(f), 0x01, 1, TAG_BOOL, WORD_CDAB);
}

void test_read_trailing_bytes(void) {
  const uint8_t f[] = {0x01, 0x03, 0x02, 0x12, 0x34, 0x00};
  decode_expect(MODBUS_DECODE_LONG, f, sizeof(f), 0x03, 1, TAG_UINT16, WORD_CDAB);
}

void test_read_quantity_1_for_32bit_types(void) {
  const uint8_t f[] = {0x01, 0x03, 0x02, 0x12, 0x34};
  decode_expect(MODBUS_DECODE_BAD_QUANTITY, f, sizeof(f), 0x03, 1, TAG_UINT32, WORD_CDAB);
  decode_expect(MODBUS_DECODE_BAD_QUANTITY, f, sizeof(f), 0x03, 1, TAG_INT32, WORD_CDAB);
  decode_expect(MODBUS_DECODE_BAD_QUANTITY, f, sizeof(f), 0x03, 1, TAG_FLOAT32, WORD_CDAB);
}

void test_read_quantity_0(void) {
  const uint8_t f[] = {0x01, 0x03, 0x00};
  decode_expect(MODBUS_DECODE_BAD_QUANTITY, f, sizeof(f), 0x03, 0, TAG_UINT16, WORD_CDAB);
  const uint8_t c[] = {0x01, 0x01, 0x00};
  decode_expect(MODBUS_DECODE_BAD_QUANTITY, c, sizeof(c), 0x01, 0, TAG_BOOL, WORD_CDAB);
}

void test_read_quantity_over_limit(void) {
  const uint8_t f[] = {0x01, 0x03, 0xFC};  // 126 registers would be 252 bytes
  decode_expect(MODBUS_DECODE_BAD_QUANTITY, f, sizeof(f), 0x03, 126, TAG_UINT16, WORD_CDAB);
  const uint8_t c[] = {0x01, 0x01, 0xFB};
  decode_expect(MODBUS_DECODE_BAD_QUANTITY, c, sizeof(c), 0x01, 2001, TAG_BOOL, WORD_CDAB);
}

void test_read_numeric_from_coils_bad_type(void) {
  const uint8_t f[] = {0x01, 0x01, 0x01, 0x01};
  decode_expect(MODBUS_DECODE_BAD_TYPE, f, sizeof(f), 0x01, 1, TAG_UINT16, WORD_CDAB);
}

void test_read_string_bad_type(void) {
  const uint8_t f[] = {0x01, 0x03, 0x02, 0x41, 0x42};
  decode_expect(MODBUS_DECODE_BAD_TYPE, f, sizeof(f), 0x03, 1, TAG_STRING, WORD_CDAB);
}

void test_read_unknown_order_32bit(void) {
  uint8_t f[16];
  size_t n = reg_frame(0x03, REGS_ABCD, 2, f);
  decode_expect(MODBUS_DECODE_BAD_ORDER, f, n, 0x03, 2, TAG_UINT32, BAD_ORDER);
  decode_expect(MODBUS_DECODE_BAD_ORDER, f, n, 0x03, 2, TAG_INT32, BAD_ORDER);
  decode_expect(MODBUS_DECODE_BAD_ORDER, f, n, 0x03, 2, TAG_FLOAT32, BAD_ORDER);
}

void test_read_null_params(void) {
  const uint8_t f[] = {0x01, 0x03, 0x02, 0x12, 0x34};
  tag_value_t out;
  TEST_ASSERT_EQUAL(MODBUS_DECODE_BAD_PARAM,
                    modbus_decode_read(NULL, 5, 0x03, 1, TAG_UINT16, WORD_CDAB, &out));
  TEST_ASSERT_EQUAL(MODBUS_DECODE_BAD_PARAM,
                    modbus_decode_read(f, sizeof(f), 0x03, 1, TAG_UINT16, WORD_CDAB, NULL));
}

// An empty eModbus message may hand over data() == NULL with size() 0.
void test_read_null_empty_frame_short(void) {
  decode_expect(MODBUS_DECODE_SHORT, NULL, 0, 0x03, 1, TAG_UINT16, WORD_CDAB);
}

// ---------------------------------------------------------------- FLOAT32 not finite

static void expect_float_bits(modbus_decode_result_t expected, uint32_t bits, word_order_t order) {
  tag_value_t in = value_u32(bits);
  uint16_t regs[2];
  TEST_ASSERT_TRUE(encode_uint32(&in, order, regs));  // same bit layout as a float
  uint8_t f[16];
  size_t n = reg_frame(0x03, regs, 2, f);
  decode_expect(expected, f, n, 0x03, 2, TAG_FLOAT32, order);
}

void test_read_float32_nan_not_finite(void) {
  expect_float_bits(MODBUS_DECODE_NOT_FINITE, 0x7FC00000UL, WORD_CDAB);  // quiet NaN
  expect_float_bits(MODBUS_DECODE_NOT_FINITE, 0xFFC00000UL, WORD_BADC);  // negative NaN
  expect_float_bits(MODBUS_DECODE_NOT_FINITE, 0x7F800001UL, WORD_DCBA);  // signalling NaN
}

void test_read_float32_inf_not_finite(void) {
  expect_float_bits(MODBUS_DECODE_NOT_FINITE, 0x7F800000UL, WORD_CDAB);  // +Inf
  expect_float_bits(MODBUS_DECODE_NOT_FINITE, 0xFF800000UL, WORD_DCBA);  // -Inf
}

// Literal CDAB frame of NaN 0x7FC00000: regs {0x0000, 0x7FC0}.
void test_read_float32_nan_cdab_literal_frame(void) {
  const uint8_t f[] = {0x01, 0x03, 0x04, 0x00, 0x00, 0x7F, 0xC0};
  decode_expect(MODBUS_DECODE_NOT_FINITE, f, sizeof(f), 0x03, 2, TAG_FLOAT32, WORD_CDAB);
}

void test_read_float32_zero_and_limits_are_ok(void) {
  const uint32_t ok[] = {0x00000000UL,   // 0.0
                         0x80000000UL,   // -0.0
                         0x00000001UL,   // smallest subnormal
                         0x7F7FFFFFUL,   // FLT_MAX
                         0xFF7FFFFFUL};  // -FLT_MAX
  for (unsigned i = 0; i < sizeof(ok) / sizeof(ok[0]); i++) {
    for (int o = 0; o < 4; o++) {
      tag_value_t in = value_u32(ok[i]);
      uint16_t regs[2];
      TEST_ASSERT_TRUE(encode_uint32(&in, ORDERS[o], regs));
      uint8_t f[16];
      size_t n = reg_frame(0x03, regs, 2, f);
      tag_value_t v = decode_expect(MODBUS_DECODE_OK, f, n, 0x03, 2, TAG_FLOAT32, ORDERS[o]);
      TEST_ASSERT_EQUAL_HEX32(ok[i], v.u32v);  // bit-exact (keeps the sign of -0.0)
    }
  }
}

// The same bits as a 32-bit integer are a normal value.
void test_read_uint32_nan_bits_are_ok(void) {
  uint8_t f[16];
  const uint16_t regs[2] = {0x7FC0, 0x0000};
  size_t n = reg_frame(0x03, regs, 2, f);
  tag_value_t v = decode_expect(MODBUS_DECODE_OK, f, n, 0x03, 2, TAG_UINT32, WORD_ABCD);
  TEST_ASSERT_EQUAL_HEX32(0x7FC00000UL, v.u32v);
}

// ---------------------------------------------------------------- read type support

void test_read_type_supported_bit_reads(void) {
  for (uint8_t fc = 0x01; fc <= 0x02; fc++) {
    TEST_ASSERT_TRUE(modbus_read_type_supported(TAG_BOOL, fc));
    TEST_ASSERT_FALSE(modbus_read_type_supported(TAG_UINT16, fc));
    TEST_ASSERT_FALSE(modbus_read_type_supported(TAG_INT16, fc));
    TEST_ASSERT_FALSE(modbus_read_type_supported(TAG_UINT32, fc));
    TEST_ASSERT_FALSE(modbus_read_type_supported(TAG_INT32, fc));
    TEST_ASSERT_FALSE(modbus_read_type_supported(TAG_FLOAT32, fc));
    TEST_ASSERT_FALSE(modbus_read_type_supported(TAG_STRING, fc));
  }
}

void test_read_type_supported_register_reads(void) {
  for (uint8_t fc = 0x03; fc <= 0x04; fc++) {
    TEST_ASSERT_TRUE(modbus_read_type_supported(TAG_BOOL, fc));
    TEST_ASSERT_TRUE(modbus_read_type_supported(TAG_UINT16, fc));
    TEST_ASSERT_TRUE(modbus_read_type_supported(TAG_INT16, fc));
    TEST_ASSERT_TRUE(modbus_read_type_supported(TAG_UINT32, fc));
    TEST_ASSERT_TRUE(modbus_read_type_supported(TAG_INT32, fc));
    TEST_ASSERT_TRUE(modbus_read_type_supported(TAG_FLOAT32, fc));
    TEST_ASSERT_FALSE(modbus_read_type_supported(TAG_STRING, fc));
    TEST_ASSERT_FALSE(modbus_read_type_supported((tag_type_t)99, fc));
  }
}

void test_read_type_supported_non_read_fc(void) {
  const uint8_t fcs[] = {0x00, 0x05, 0x06, 0x0F, 0x10, 0x2B, 0x83};
  for (unsigned i = 0; i < sizeof(fcs); i++) {
    TEST_ASSERT_FALSE(modbus_read_type_supported(TAG_BOOL, fcs[i]));
    TEST_ASSERT_FALSE(modbus_read_type_supported(TAG_UINT16, fcs[i]));
  }
}

// ---------------------------------------------------------------- request function codes

void test_is_read_fc_only_01_to_04(void) {
  for (unsigned fc = 0; fc <= 0xFF; fc++) {
    const bool expected = fc >= 0x01 && fc <= 0x04;
    TEST_ASSERT_EQUAL_MESSAGE(expected, modbus_is_read_fc((uint8_t)fc), "fc");
  }
}

// Unintended actuator write: a read with FC05/06/0F/10 must be refused.
void test_is_read_fc_refuses_write_codes(void) {
  TEST_ASSERT_FALSE(modbus_is_read_fc(0x05));
  TEST_ASSERT_FALSE(modbus_is_read_fc(0x06));
  TEST_ASSERT_FALSE(modbus_is_read_fc(0x0F));
  TEST_ASSERT_FALSE(modbus_is_read_fc(0x10));
  TEST_ASSERT_FALSE(modbus_is_read_fc(0x00));
  TEST_ASSERT_FALSE(modbus_is_read_fc(0x83));
}

void test_write_fc_fits_valid_combinations(void) {
  TEST_ASSERT_TRUE(modbus_write_fc_fits(0x05, TAG_BOOL, 1));
  TEST_ASSERT_TRUE(modbus_write_fc_fits(0x06, TAG_UINT16, 1));
  TEST_ASSERT_TRUE(modbus_write_fc_fits(0x06, TAG_INT16, 1));
  TEST_ASSERT_TRUE(modbus_write_fc_fits(0x10, TAG_UINT16, 1));
  TEST_ASSERT_TRUE(modbus_write_fc_fits(0x10, TAG_INT16, 1));
  TEST_ASSERT_TRUE(modbus_write_fc_fits(0x10, TAG_UINT32, 2));
  TEST_ASSERT_TRUE(modbus_write_fc_fits(0x10, TAG_INT32, 2));
  TEST_ASSERT_TRUE(modbus_write_fc_fits(0x10, TAG_FLOAT32, 2));
}

void test_write_fc_fits_refuses_read_codes(void) {
  const tag_type_t types[] = {TAG_BOOL, TAG_UINT16, TAG_INT16, TAG_UINT32, TAG_INT32, TAG_FLOAT32};
  for (uint8_t fc = 0x01; fc <= 0x04; fc++) {
    for (unsigned t = 0; t < sizeof(types) / sizeof(types[0]); t++) {
      TEST_ASSERT_FALSE(modbus_write_fc_fits(fc, types[t], 1));
      TEST_ASSERT_FALSE(modbus_write_fc_fits(fc, types[t], 2));
    }
  }
}

void test_write_fc_fits_refuses_type_mismatch(void) {
  TEST_ASSERT_FALSE(modbus_write_fc_fits(0x05, TAG_UINT16, 1));   // coil from a number
  TEST_ASSERT_FALSE(modbus_write_fc_fits(0x06, TAG_BOOL, 1));     // BOOL never encoded
  TEST_ASSERT_FALSE(modbus_write_fc_fits(0x10, TAG_BOOL, 1));
  TEST_ASSERT_FALSE(modbus_write_fc_fits(0x06, TAG_UINT32, 2));   // half a 32-bit value
  TEST_ASSERT_FALSE(modbus_write_fc_fits(0x06, TAG_FLOAT32, 2));
  TEST_ASSERT_FALSE(modbus_write_fc_fits(0x06, TAG_INT32, 2));
  TEST_ASSERT_FALSE(modbus_write_fc_fits(0x10, TAG_STRING, 1));
  TEST_ASSERT_FALSE(modbus_write_fc_fits(0x0F, TAG_BOOL, 1));     // FC0F not implemented
  TEST_ASSERT_FALSE(modbus_write_fc_fits(0x00, TAG_UINT16, 1));
}

void test_write_fc_fits_refuses_quantity_mismatch(void) {
  TEST_ASSERT_FALSE(modbus_write_fc_fits(0x05, TAG_BOOL, 2));
  TEST_ASSERT_FALSE(modbus_write_fc_fits(0x06, TAG_UINT16, 2));
  TEST_ASSERT_FALSE(modbus_write_fc_fits(0x10, TAG_UINT16, 2));   // second register = 0
  TEST_ASSERT_FALSE(modbus_write_fc_fits(0x10, TAG_FLOAT32, 1));
  TEST_ASSERT_FALSE(modbus_write_fc_fits(0x10, TAG_UINT32, 0));
}

void test_result_names(void) {
  TEST_ASSERT_EQUAL_STRING("OK", modbus_decode_result_name(MODBUS_DECODE_OK));
  TEST_ASSERT_EQUAL_STRING("WRITE_ECHO", modbus_decode_result_name(MODBUS_DECODE_WRITE_ECHO));
  TEST_ASSERT_EQUAL_STRING("EXCEPTION", modbus_decode_result_name(MODBUS_DECODE_EXCEPTION));
  TEST_ASSERT_EQUAL_STRING("BAD_FC", modbus_decode_result_name(MODBUS_DECODE_BAD_FC));
  TEST_ASSERT_EQUAL_STRING("BAD_QUANTITY", modbus_decode_result_name(MODBUS_DECODE_BAD_QUANTITY));
  TEST_ASSERT_EQUAL_STRING("BAD_TYPE", modbus_decode_result_name(MODBUS_DECODE_BAD_TYPE));
  TEST_ASSERT_EQUAL_STRING("BAD_ORDER", modbus_decode_result_name(MODBUS_DECODE_BAD_ORDER));
  TEST_ASSERT_EQUAL_STRING("SHORT", modbus_decode_result_name(MODBUS_DECODE_SHORT));
  TEST_ASSERT_EQUAL_STRING("LONG", modbus_decode_result_name(MODBUS_DECODE_LONG));
  TEST_ASSERT_EQUAL_STRING("BYTECOUNT", modbus_decode_result_name(MODBUS_DECODE_BYTECOUNT));
  TEST_ASSERT_EQUAL_STRING("BAD_PARAM", modbus_decode_result_name(MODBUS_DECODE_BAD_PARAM));
  TEST_ASSERT_EQUAL_STRING("NOT_FINITE", modbus_decode_result_name(MODBUS_DECODE_NOT_FINITE));
  TEST_ASSERT_EQUAL_STRING("UNKNOWN", modbus_decode_result_name((modbus_decode_result_t)77));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_encode_uint16);
  RUN_TEST(test_encode_int16_negative);
  RUN_TEST(test_decode_uint32_abcd);
  RUN_TEST(test_decode_uint32_cdab);
  RUN_TEST(test_decode_int32_negative_abcd);
  RUN_TEST(test_decode_int32_negative_cdab);
  RUN_TEST(test_decode_uint32_badc);
  RUN_TEST(test_decode_uint32_dcba);
  RUN_TEST(test_decode_int32_minus2_all_orders);
  RUN_TEST(test_decode_float32_all_orders);
  RUN_TEST(test_decode_32bit_unknown_order_fails_untouched);
  RUN_TEST(test_encode_uint32_abcd);
  RUN_TEST(test_encode_uint32_cdab);
  RUN_TEST(test_encode_uint32_all_orders);
  RUN_TEST(test_encode_int32_minus2_all_orders);
  RUN_TEST(test_encode_float32_all_orders);
  RUN_TEST(test_encode_32bit_unknown_order_fails_untouched);
  RUN_TEST(test_encode_int32_round_trip);
  RUN_TEST(test_encode_float32_abcd);
  RUN_TEST(test_encode_float32_cdab);

  RUN_TEST(test_read_uint32_all_orders);
  RUN_TEST(test_read_int32_minus2_all_orders);
  RUN_TEST(test_read_float32_all_orders);
  RUN_TEST(test_read_float32_cdab_literal_frame);
  RUN_TEST(test_read_32bit_round_trip_all_types_orders);
  RUN_TEST(test_read_uint16_0x8000);
  RUN_TEST(test_read_int16_0x8000_is_min);
  RUN_TEST(test_read_int16_minus2);
  RUN_TEST(test_read_16bit_ignores_unknown_order);
  RUN_TEST(test_read_uint16_extra_registers_uses_first);
  RUN_TEST(test_read_bool_fc01_bit_set);
  RUN_TEST(test_read_bool_fc01_bit_clear);
  RUN_TEST(test_read_bool_fc01_other_bits_ignored);
  RUN_TEST(test_read_bool_fc02_bit_set);
  RUN_TEST(test_read_bool_fc01_nine_coils_two_bytes);
  RUN_TEST(test_read_bool_fc03_zero_is_false);
  RUN_TEST(test_read_bool_fc03_0x0001_is_true);
  RUN_TEST(test_read_bool_fc04_0x0100_is_true);
  RUN_TEST(test_read_max_register_frame);
  RUN_TEST(test_read_max_coil_frame);

  RUN_TEST(test_read_empty_frame_short);
  RUN_TEST(test_read_one_byte_short);
  RUN_TEST(test_read_two_bytes_short);
  RUN_TEST(test_read_exception_frame);
  RUN_TEST(test_read_exception_two_bytes);
  RUN_TEST(test_read_write_echo_fc05);
  RUN_TEST(test_read_write_echo_fc06);
  RUN_TEST(test_read_write_echo_fc0f);
  RUN_TEST(test_read_write_echo_fc10);
  RUN_TEST(test_read_write_echo_short_frame);
  RUN_TEST(test_read_write_fc_reply_to_read_is_bad_fc);
  RUN_TEST(test_read_write_request_other_fc_reply_is_bad_fc);
  RUN_TEST(test_read_fc_mismatch);
  RUN_TEST(test_read_request_fc_not_a_read);
  RUN_TEST(test_read_bytecount_larger_than_expected);
  RUN_TEST(test_read_bytecount_smaller_than_expected);
  RUN_TEST(test_read_coil_bytecount_mismatch);
  RUN_TEST(test_read_truncated_data);
  RUN_TEST(test_read_header_only);
  RUN_TEST(test_read_coil_no_data_byte);
  RUN_TEST(test_read_trailing_bytes);
  RUN_TEST(test_read_quantity_1_for_32bit_types);
  RUN_TEST(test_read_quantity_0);
  RUN_TEST(test_read_quantity_over_limit);
  RUN_TEST(test_read_numeric_from_coils_bad_type);
  RUN_TEST(test_read_string_bad_type);
  RUN_TEST(test_read_unknown_order_32bit);
  RUN_TEST(test_read_null_params);
  RUN_TEST(test_read_null_empty_frame_short);
  RUN_TEST(test_read_float32_nan_not_finite);
  RUN_TEST(test_read_float32_inf_not_finite);
  RUN_TEST(test_read_float32_nan_cdab_literal_frame);
  RUN_TEST(test_read_float32_zero_and_limits_are_ok);
  RUN_TEST(test_read_uint32_nan_bits_are_ok);
  RUN_TEST(test_read_type_supported_bit_reads);
  RUN_TEST(test_read_type_supported_register_reads);
  RUN_TEST(test_read_type_supported_non_read_fc);
  RUN_TEST(test_is_read_fc_only_01_to_04);
  RUN_TEST(test_is_read_fc_refuses_write_codes);
  RUN_TEST(test_write_fc_fits_valid_combinations);
  RUN_TEST(test_write_fc_fits_refuses_read_codes);
  RUN_TEST(test_write_fc_fits_refuses_type_mismatch);
  RUN_TEST(test_write_fc_fits_refuses_quantity_mismatch);
  RUN_TEST(test_result_names);
  return UNITY_END();
}
