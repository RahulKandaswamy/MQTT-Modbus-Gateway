// Per-unit hotspot credentials (ISS-020, ADR 0020): SHA-256 / HMAC known
// answers and the derivation, against vectors computed with
// scripts/hotspot_password.py (Python hmac/hashlib).
#include <unity.h>
#include <string.h>
#include "wifi_hotspot_cred.h"

void setUp(void) {}
void tearDown(void) {}

static void hex_to_bytes(const char* hex, uint8_t* out, size_t n){
  for(size_t i = 0; i < n; i++){
    unsigned v = 0;
    for(int j = 0; j < 2; j++){
      char c = hex[2 * i + j];
      v <<= 4;
      if(c >= '0' && c <= '9') v |= (unsigned)(c - '0');
      else if(c >= 'a' && c <= 'f') v |= (unsigned)(c - 'a' + 10);
      else if(c >= 'A' && c <= 'F') v |= (unsigned)(c - 'A' + 10);
    }
    out[i] = (uint8_t)v;
  }
}

static void assert_sha256(const char* msg, size_t len, const char* expectHex){
  uint8_t expect[32], got[32];
  hex_to_bytes(expectHex, expect, 32);
  wifi_hotspot_sha256((const uint8_t*)msg, len, got);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(expect, got, 32);
}

// The shared test key: bytes 0x00..0x1f.
static void test_key(uint8_t key[WIFI_HOTSPOT_KEY_LEN]){
  for(unsigned i = 0; i < WIFI_HOTSPOT_KEY_LEN; i++) key[i] = (uint8_t)i;
}

static void derive_hex(const char* macHex, char ssid[WIFI_HOTSPOT_SSID_SIZE],
                       char pw[WIFI_HOTSPOT_PASS_SIZE]){
  uint8_t key[WIFI_HOTSPOT_KEY_LEN], mac[6];
  test_key(key);
  hex_to_bytes(macHex, mac, 6);
  wifi_hotspot_cred_derive(key, mac, ssid, pw);
}

/* ---------------------------------------------------------------- SHA-256 */

void test_sha256_abc_fips180(void){
  assert_sha256("abc", 3, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
}

void test_sha256_empty(void){
  assert_sha256("", 0, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
}

void test_sha256_two_blocks_fips180(void){
  const char* m = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";  // 56 bytes: padding spills
  assert_sha256(m, strlen(m), "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
}

void test_sha256_million_a_streamed_in_odd_chunks(void){
  static char chunk[997];
  memset(chunk, 'a', sizeof(chunk));
  wifi_hotspot_sha256_t ctx;
  wifi_hotspot_sha256_init(&ctx);
  size_t left = 1000000;
  while(left > 0){
    size_t n = left < sizeof(chunk) ? left : sizeof(chunk);
    wifi_hotspot_sha256_update(&ctx, (const uint8_t*)chunk, n);
    left -= n;
  }
  uint8_t got[32], expect[32];
  wifi_hotspot_sha256_final(&ctx, got);
  hex_to_bytes("cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0", expect, 32);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(expect, got, 32);
}

// Padding edge cases: 55 = the last length whose padding fits one block,
// 56 = the first that needs a second block, 63 / 64 / 65 around a full block.
void test_sha256_a_repeated_around_block_edges(void){
  static const struct { size_t n; const char* hex; } v[] = {
    {55, "9f4390f8d30c2dd92ec9f095b65e2b9ae9b0a925a5258e241c9f1e910f734318"},
    {56, "b35439a4ac6f0948b6d6f9e3c6af0f5f590ce20f1bde7090ef7970686ec6738a"},
    {63, "7d3e74a05d7db15bce4ad9ec0658ea98e3f06eeecf16b4c6fff2da457ddc2f34"},
    {64, "ffe054fe7ae0cb6dc65c3af9b61d5209f439851db43d0ba5997337df154668eb"},
    {65, "635361c48bb9eab14198e76ea8ab7f1a41685d6ad62aa9146d301d4f17eb0ae0"},
  };
  char buf[65];
  memset(buf, 'a', sizeof(buf));
  for(size_t i = 0; i < sizeof(v) / sizeof(v[0]); i++){
    assert_sha256(buf, v[i].n, v[i].hex);
  }
}

void test_sha256_final_wipes_context(void){
  wifi_hotspot_sha256_t ctx;
  wifi_hotspot_sha256_init(&ctx);
  wifi_hotspot_sha256_update(&ctx, (const uint8_t*)"secret", 6);
  uint8_t out[32];
  wifi_hotspot_sha256_final(&ctx, out);
  static const uint8_t zero[sizeof(ctx)] = {0};
  TEST_ASSERT_EQUAL_MEMORY(zero, &ctx, sizeof(ctx));
}

/* ------------------------------------------------------------ HMAC-SHA256 */

void test_hmac_rfc4231_case1(void){
  uint8_t key[20];
  memset(key, 0x0b, sizeof(key));
  uint8_t got[32], expect[32];
  wifi_hotspot_hmac_sha256(key, sizeof(key), (const uint8_t*)"Hi There", 8, got);
  hex_to_bytes("b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7", expect, 32);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(expect, got, 32);
}

void test_hmac_rfc4231_case2(void){
  const char* msg = "what do ya want for nothing?";
  uint8_t got[32], expect[32];
  wifi_hotspot_hmac_sha256((const uint8_t*)"Jefe", 4, (const uint8_t*)msg, strlen(msg), got);
  hex_to_bytes("5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843", expect, 32);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(expect, got, 32);
}

void test_hmac_rfc4231_case6_key_longer_than_block(void){
  uint8_t key[131];
  memset(key, 0xaa, sizeof(key));
  const char* msg = "Test Using Larger Than Block-Size Key - Hash Key First";
  uint8_t got[32], expect[32];
  wifi_hotspot_hmac_sha256(key, sizeof(key), (const uint8_t*)msg, strlen(msg), got);
  hex_to_bytes("60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54", expect, 32);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(expect, got, 32);
}

// NIST HMAC example "keylen=blocklen": a key of exactly 64 bytes is used as is.
void test_hmac_key_exactly_one_block(void){
  uint8_t key[64];
  for(unsigned i = 0; i < sizeof(key); i++) key[i] = (uint8_t)i;
  const char* msg = "Sample message for keylen=blocklen";
  uint8_t got[32], expect[32];
  wifi_hotspot_hmac_sha256(key, sizeof(key), (const uint8_t*)msg, strlen(msg), got);
  hex_to_bytes("8bb9a1db9806f20df7f77b82138c7914d174d59e13dc4d0169c9057b133e1d62", expect, 32);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(expect, got, 32);
}

// 65 bytes: the first length that is hashed first.
void test_hmac_key_one_byte_over_block(void){
  uint8_t key[65];
  for(unsigned i = 0; i < sizeof(key); i++) key[i] = (uint8_t)i;
  const char* msg = "Sample message for keylen=blocklen";
  uint8_t got[32], expect[32];
  wifi_hotspot_hmac_sha256(key, sizeof(key), (const uint8_t*)msg, strlen(msg), got);
  hex_to_bytes("5890dd7c325a59c6f25bf72df2554a72eca5d41d77166ad3b15cf58b7ee6ec64", expect, 32);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(expect, got, 32);
}

/* ------------------------------------------------------- Key fingerprint */

void test_key_fingerprint_test_key_matches_python_reference(void){
  uint8_t key[WIFI_HOTSPOT_KEY_LEN];
  test_key(key);
  char fp[WIFI_HOTSPOT_KEY_FP_SIZE];
  memset(fp, 0x7E, sizeof(fp));
  wifi_hotspot_key_fingerprint(key, fp);
  TEST_ASSERT_EQUAL_STRING("283B9DAB", fp);
}

void test_key_fingerprint_other_key(void){
  uint8_t key[WIFI_HOTSPOT_KEY_LEN];
  memset(key, 0x5a, sizeof(key));
  char fp[WIFI_HOTSPOT_KEY_FP_SIZE];
  wifi_hotspot_key_fingerprint(key, fp);
  TEST_ASSERT_EQUAL_STRING("FF91EAE0", fp);
}

/* ------------------------------------------------------------ Derivation */

void test_derive_shared_vector_matches_python_reference(void){
  char ssid[WIFI_HOTSPOT_SSID_SIZE], pw[WIFI_HOTSPOT_PASS_SIZE];
  derive_hex("246F28123456", ssid, pw);
  TEST_ASSERT_EQUAL_STRING("Xpredict_Gateway_3456", ssid);
  TEST_ASSERT_EQUAL_STRING("4AVF-QN8Q-GNV8", pw);
}

void test_derive_more_vectors_match_python_reference(void){
  static const struct { const char* mac; const char* ssid; const char* pw; } v[] = {
    {"246F28123457", "Xpredict_Gateway_3457", "GY84-YPZJ-FZB7"},
    {"000000000001", "Xpredict_Gateway_0001", "0Y02-CBYY-GQWT"},
    {"FFFFFFFFFFFE", "Xpredict_Gateway_FFFE", "2DSR-JQ2D-PF3G"},
    {"A0B1C2D3E4F5", "Xpredict_Gateway_E4F5", "HQSX-E42Y-G817"},
  };
  for(size_t i = 0; i < sizeof(v) / sizeof(v[0]); i++){
    char ssid[WIFI_HOTSPOT_SSID_SIZE], pw[WIFI_HOTSPOT_PASS_SIZE];
    derive_hex(v[i].mac, ssid, pw);
    TEST_ASSERT_EQUAL_STRING_MESSAGE(v[i].ssid, ssid, v[i].mac);
    TEST_ASSERT_EQUAL_STRING_MESSAGE(v[i].pw, pw, v[i].mac);
  }
}

void test_derive_neighbouring_macs_give_different_passwords(void){
  char s1[WIFI_HOTSPOT_SSID_SIZE], p1[WIFI_HOTSPOT_PASS_SIZE];
  char s2[WIFI_HOTSPOT_SSID_SIZE], p2[WIFI_HOTSPOT_PASS_SIZE];
  derive_hex("246F28123456", s1, p1);
  derive_hex("246F28123457", s2, p2);
  TEST_ASSERT_TRUE(strcmp(s1, s2) != 0);
  TEST_ASSERT_TRUE(strcmp(p1, p2) != 0);
}

void test_derive_same_ssid_suffix_different_oui_gives_different_password(void){
  // The SSID only shows the last 2 bytes; the password depends on all 6.
  char s1[WIFI_HOTSPOT_SSID_SIZE], p1[WIFI_HOTSPOT_PASS_SIZE];
  char s2[WIFI_HOTSPOT_SSID_SIZE], p2[WIFI_HOTSPOT_PASS_SIZE];
  derive_hex("246F28123456", s1, p1);
  derive_hex("7C9EBD003456", s2, p2);
  TEST_ASSERT_EQUAL_STRING(s1, s2);
  TEST_ASSERT_TRUE(strcmp(p1, p2) != 0);
}

void test_derive_other_key_gives_other_password_same_ssid(void){
  uint8_t key[WIFI_HOTSPOT_KEY_LEN], mac[6];
  test_key(key);
  hex_to_bytes("246F28123456", mac, 6);
  char s1[WIFI_HOTSPOT_SSID_SIZE], p1[WIFI_HOTSPOT_PASS_SIZE];
  char s2[WIFI_HOTSPOT_SSID_SIZE], p2[WIFI_HOTSPOT_PASS_SIZE];
  wifi_hotspot_cred_derive(key, mac, s1, p1);
  key[31] ^= 0x01;
  wifi_hotspot_cred_derive(key, mac, s2, p2);
  TEST_ASSERT_EQUAL_STRING(s1, s2);
  TEST_ASSERT_TRUE(strcmp(p1, p2) != 0);
}

void test_derive_is_deterministic(void){
  char s1[WIFI_HOTSPOT_SSID_SIZE], p1[WIFI_HOTSPOT_PASS_SIZE];
  char s2[WIFI_HOTSPOT_SSID_SIZE], p2[WIFI_HOTSPOT_PASS_SIZE];
  derive_hex("A0B1C2D3E4F5", s1, p1);
  derive_hex("A0B1C2D3E4F5", s2, p2);
  TEST_ASSERT_EQUAL_STRING(s1, s2);
  TEST_ASSERT_EQUAL_STRING(p1, p2);
}

void test_derive_format_and_alphabet_over_many_macs(void){
  uint8_t key[WIFI_HOTSPOT_KEY_LEN];
  test_key(key);
  for(unsigned n = 0; n < 2000u; n++){
    uint8_t mac[6] = {0x24, 0x6F, 0x28, (uint8_t)(n >> 16), (uint8_t)(n >> 8), (uint8_t)n};
    char ssid[WIFI_HOTSPOT_SSID_SIZE], pw[WIFI_HOTSPOT_PASS_SIZE];
    memset(ssid, 0x7E, sizeof(ssid));
    memset(pw, 0x7E, sizeof(pw));
    wifi_hotspot_cred_derive(key, mac, ssid, pw);

    TEST_ASSERT_EQUAL_size_t(WIFI_HOTSPOT_SSID_SIZE - 1u, strlen(ssid));
    TEST_ASSERT_EQUAL_INT(0, strncmp(ssid, "Xpredict_Gateway_", 17));
    TEST_ASSERT_EQUAL_size_t(14u, strlen(pw));
    for(unsigned i = 0; i < 14u; i++){
      char c = pw[i];
      if(i == 4u || i == 9u){
        TEST_ASSERT_EQUAL_CHAR('-', c);
        continue;
      }
      TEST_ASSERT_NOT_NULL(strchr(WIFI_HOTSPOT_ALPHABET, c));
      TEST_ASSERT_TRUE(c != 'I' && c != 'L' && c != 'O' && c != 'U' && c != '\0');
    }
  }
}

void test_alphabet_has_no_ambiguous_letters(void){
  TEST_ASSERT_EQUAL_size_t(32u, strlen(WIFI_HOTSPOT_ALPHABET));
  TEST_ASSERT_NULL(strchr(WIFI_HOTSPOT_ALPHABET, 'I'));
  TEST_ASSERT_NULL(strchr(WIFI_HOTSPOT_ALPHABET, 'L'));
  TEST_ASSERT_NULL(strchr(WIFI_HOTSPOT_ALPHABET, 'O'));
  TEST_ASSERT_NULL(strchr(WIFI_HOTSPOT_ALPHABET, 'U'));
}

void test_derive_ssid_hex_is_upper_case(void){
  char ssid[WIFI_HOTSPOT_SSID_SIZE], pw[WIFI_HOTSPOT_PASS_SIZE];
  derive_hex("246F28ABCDEF", ssid, pw);
  TEST_ASSERT_EQUAL_STRING("Xpredict_Gateway_CDEF", ssid);
}

/* ------------------------------------------------------------ MAC check */

void test_mac_plausible_accepts_factory_mac(void){
  const uint8_t mac[6] = {0x24, 0x6F, 0x28, 0x12, 0x34, 0x56};
  TEST_ASSERT_TRUE(wifi_hotspot_mac_plausible(mac));
}

void test_mac_plausible_rejects_all_zero(void){
  const uint8_t mac[6] = {0};
  TEST_ASSERT_FALSE(wifi_hotspot_mac_plausible(mac));
}

void test_mac_plausible_rejects_all_ff(void){
  const uint8_t mac[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
  TEST_ASSERT_FALSE(wifi_hotspot_mac_plausible(mac));
}

void test_mac_plausible_rejects_multicast(void){
  const uint8_t mac[6] = {0x25, 0x6F, 0x28, 0x12, 0x34, 0x56};
  TEST_ASSERT_FALSE(wifi_hotspot_mac_plausible(mac));
}

void test_wipe_zeroes_buffer(void){
  uint8_t b[17];
  memset(b, 0xA5, sizeof(b));
  wifi_hotspot_wipe(b, sizeof(b));
  static const uint8_t zero[17] = {0};
  TEST_ASSERT_EQUAL_MEMORY(zero, b, sizeof(b));
}

int main(int, char**){
  UNITY_BEGIN();
  RUN_TEST(test_sha256_abc_fips180);
  RUN_TEST(test_sha256_empty);
  RUN_TEST(test_sha256_two_blocks_fips180);
  RUN_TEST(test_sha256_million_a_streamed_in_odd_chunks);
  RUN_TEST(test_sha256_a_repeated_around_block_edges);
  RUN_TEST(test_sha256_final_wipes_context);
  RUN_TEST(test_hmac_rfc4231_case1);
  RUN_TEST(test_hmac_rfc4231_case2);
  RUN_TEST(test_hmac_rfc4231_case6_key_longer_than_block);
  RUN_TEST(test_hmac_key_exactly_one_block);
  RUN_TEST(test_hmac_key_one_byte_over_block);
  RUN_TEST(test_key_fingerprint_test_key_matches_python_reference);
  RUN_TEST(test_key_fingerprint_other_key);
  RUN_TEST(test_derive_shared_vector_matches_python_reference);
  RUN_TEST(test_derive_more_vectors_match_python_reference);
  RUN_TEST(test_derive_neighbouring_macs_give_different_passwords);
  RUN_TEST(test_derive_same_ssid_suffix_different_oui_gives_different_password);
  RUN_TEST(test_derive_other_key_gives_other_password_same_ssid);
  RUN_TEST(test_derive_is_deterministic);
  RUN_TEST(test_derive_format_and_alphabet_over_many_macs);
  RUN_TEST(test_alphabet_has_no_ambiguous_letters);
  RUN_TEST(test_derive_ssid_hex_is_upper_case);
  RUN_TEST(test_mac_plausible_accepts_factory_mac);
  RUN_TEST(test_mac_plausible_rejects_all_zero);
  RUN_TEST(test_mac_plausible_rejects_all_ff);
  RUN_TEST(test_mac_plausible_rejects_multicast);
  RUN_TEST(test_wipe_zeroes_buffer);
  return UNITY_END();
}
