// Host-side unit tests for GET / (the portal built into the firmware, ADR 0006).
// Run with:  pio test -e native -f test_web_portal

#include <stdint.h>
#include <string.h>
#include <unity.h>

#include "web_portal.h"

// gzip of the empty string, as Python gzip.compress(b"", 9, mtime=0) writes
// it: header (magic, CM 8, FLG 0, MTIME 0, XFL 2, OS 255), the empty
// deflate block, CRC32 0, ISIZE 0.
static const uint8_t kEmptyGz[] = {0x1f, 0x8b, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0xff,
                                   0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};

// A 1234-byte page (ISIZE little-endian in the last 4 bytes); the deflate
// data itself is not checked by web_portal_gzip_valid.
static uint8_t gGz[64];
static const uint32_t kHtmlLen = 1234;

static web_portal_asset_t gAsset;
static web_portal_reply_t gReply;

static void make_asset(void) {
  memset(gGz, 0, sizeof(gGz));
  memcpy(gGz, kEmptyGz, 10);
  gGz[sizeof(gGz) - 4] = (uint8_t)(kHtmlLen & 0xff);
  gGz[sizeof(gGz) - 3] = (uint8_t)((kHtmlLen >> 8) & 0xff);
  gGz[sizeof(gGz) - 2] = 0;
  gGz[sizeof(gGz) - 1] = 0;
  gAsset.gz = gGz;
  gAsset.gzLen = sizeof(gGz);
  gAsset.htmlLen = kHtmlLen;
  gAsset.htmlSha256 = "0123456789ab";
}

void setUp(void) {
  make_asset();
  memset(&gReply, 0xA5, sizeof(gReply));  // garbage: every field must be set
}
void tearDown(void) {}

static void assert_missing_reply(void) {
  TEST_ASSERT_EQUAL(500, gReply.code);
  TEST_ASSERT_EQUAL_STRING("text/plain", gReply.contentType);
  TEST_ASSERT_NULL(gReply.contentEncoding);
  TEST_ASSERT_EQUAL_STRING(WEB_PORTAL_CACHE_CONTROL, gReply.cacheControl);
  TEST_ASSERT_EQUAL(strlen(WEB_PORTAL_MISSING_MSG), gReply.bodyLen);
  TEST_ASSERT_EQUAL_MEMORY(WEB_PORTAL_MISSING_MSG, gReply.body, gReply.bodyLen);
}

// ------------------------------------------------------------ gzip check

void test_gzip_valid_empty_member(void) {
  TEST_ASSERT_TRUE(web_portal_gzip_valid(kEmptyGz, sizeof(kEmptyGz), 0));
}

void test_gzip_valid_isize_matches(void) {
  TEST_ASSERT_TRUE(web_portal_gzip_valid(gGz, sizeof(gGz), kHtmlLen));
}

void test_gzip_isize_mismatch_is_invalid(void) {
  TEST_ASSERT_FALSE(web_portal_gzip_valid(gGz, sizeof(gGz), kHtmlLen + 1));
  TEST_ASSERT_FALSE(web_portal_gzip_valid(kEmptyGz, sizeof(kEmptyGz), 1));
}

void test_gzip_null_is_invalid(void) {
  TEST_ASSERT_FALSE(web_portal_gzip_valid(NULL, sizeof(gGz), kHtmlLen));
}

void test_gzip_shorter_than_minimum_is_invalid(void) {
  // Minimum: 10-byte header + 2-byte empty deflate block + 8-byte trailer.
  TEST_ASSERT_EQUAL(20, WEB_PORTAL_GZIP_MIN_LEN);
  TEST_ASSERT_FALSE(web_portal_gzip_valid(kEmptyGz, 19, 0));  // trailer bytes still all 0
  TEST_ASSERT_FALSE(web_portal_gzip_valid(kEmptyGz, 18, 0));
  TEST_ASSERT_FALSE(web_portal_gzip_valid(kEmptyGz, 2, 0));
  TEST_ASSERT_FALSE(web_portal_gzip_valid(kEmptyGz, 0, 0));
}

void test_gzip_minimum_length_is_valid(void) {
  TEST_ASSERT_TRUE(web_portal_gzip_valid(kEmptyGz, WEB_PORTAL_GZIP_MIN_LEN, 0));
}

void test_gzip_wrong_magic_is_invalid(void) {
  gGz[0] = 0x1e;
  TEST_ASSERT_FALSE(web_portal_gzip_valid(gGz, sizeof(gGz), kHtmlLen));
  make_asset();
  gGz[1] = 0x8c;
  TEST_ASSERT_FALSE(web_portal_gzip_valid(gGz, sizeof(gGz), kHtmlLen));
}

void test_gzip_plain_html_is_invalid(void) {
  static const char html[] = "<!DOCTYPE html><html><body>portal</body></html>";
  TEST_ASSERT_FALSE(
      web_portal_gzip_valid((const uint8_t*)html, sizeof(html) - 1, sizeof(html) - 1));
}

void test_gzip_not_deflate_is_invalid(void) {
  gGz[2] = 0x07;  // CM must be 8
  TEST_ASSERT_FALSE(web_portal_gzip_valid(gGz, sizeof(gGz), kHtmlLen));
}

void test_gzip_reserved_flag_bits_are_invalid(void) {
  gGz[3] = 0x20;  // FLG bits 5..7 are reserved and must be zero
  TEST_ASSERT_FALSE(web_portal_gzip_valid(gGz, sizeof(gGz), kHtmlLen));
}

// ----------------------------------------------------------------- reply

void test_reply_serves_embedded_gzip(void) {
  web_portal_reply(&gAsset, &gReply);
  TEST_ASSERT_EQUAL(200, gReply.code);
  TEST_ASSERT_EQUAL_STRING("text/html; charset=utf-8", gReply.contentType);
  TEST_ASSERT_EQUAL_STRING("gzip", gReply.contentEncoding);
  TEST_ASSERT_EQUAL_STRING("no-cache", gReply.cacheControl);
  TEST_ASSERT_EQUAL_PTR(gGz, gReply.body);  // served from flash, not copied
  TEST_ASSERT_EQUAL(sizeof(gGz), gReply.bodyLen);
}

void test_reply_null_asset_is_500_text(void) {
  web_portal_reply(NULL, &gReply);
  assert_missing_reply();
}

void test_reply_empty_asset_is_500_text(void) {
  gAsset.gz = NULL;
  gAsset.gzLen = 0;
  web_portal_reply(&gAsset, &gReply);
  assert_missing_reply();
}

void test_reply_corrupt_asset_is_500_text(void) {
  gGz[0] = 0;
  web_portal_reply(&gAsset, &gReply);
  assert_missing_reply();
}

void test_reply_truncated_asset_is_500_text(void) {
  gAsset.gzLen = sizeof(gGz) - 1;  // trailer cut: ISIZE no longer matches
  web_portal_reply(&gAsset, &gReply);
  assert_missing_reply();
}

void test_reply_null_out_does_not_crash(void) {
  web_portal_reply(&gAsset, NULL);
  TEST_PASS();
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_gzip_valid_empty_member);
  RUN_TEST(test_gzip_valid_isize_matches);
  RUN_TEST(test_gzip_isize_mismatch_is_invalid);
  RUN_TEST(test_gzip_null_is_invalid);
  RUN_TEST(test_gzip_shorter_than_minimum_is_invalid);
  RUN_TEST(test_gzip_minimum_length_is_valid);
  RUN_TEST(test_gzip_wrong_magic_is_invalid);
  RUN_TEST(test_gzip_plain_html_is_invalid);
  RUN_TEST(test_gzip_not_deflate_is_invalid);
  RUN_TEST(test_gzip_reserved_flag_bits_are_invalid);
  RUN_TEST(test_reply_serves_embedded_gzip);
  RUN_TEST(test_reply_null_asset_is_500_text);
  RUN_TEST(test_reply_empty_asset_is_500_text);
  RUN_TEST(test_reply_corrupt_asset_is_500_text);
  RUN_TEST(test_reply_truncated_asset_is_500_text);
  RUN_TEST(test_reply_null_out_does_not_crash);
  return UNITY_END();
}
