#include "wifi_hotspot_cred.h"

#include <string.h>

/**
 * @file wifi_hotspot_cred.cpp
 * @brief Per-unit hotspot credentials (ISS-020, ADR 0020); see the header.
 *
 * A small portable SHA-256 instead of mbedtls, so that the native tests run
 * the exact code the firmware runs. Speed does not matter: it runs once per
 * boot on 21 bytes of input.
 */

void wifi_hotspot_wipe(void* p, size_t n){
  volatile uint8_t* v = (volatile uint8_t*)p;
  while(n-- > 0u){
    *v++ = 0u;
  }
}

/* ---------------------------------------------------------------- SHA-256 */

static const uint32_t kSha256K[64] = {
  0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
  0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
  0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
  0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
  0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
  0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
  0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
  0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
};

static inline uint32_t rotr32(uint32_t x, unsigned n){
  return (x >> n) | (x << (32u - n));
}

static void sha256_compress(uint32_t h[8], const uint8_t block[WIFI_HOTSPOT_SHA256_BLOCK]){
  uint32_t w[64];
  for(unsigned i = 0; i < 16u; i++){
    w[i] = ((uint32_t)block[4u * i] << 24) | ((uint32_t)block[4u * i + 1u] << 16) |
           ((uint32_t)block[4u * i + 2u] << 8) | (uint32_t)block[4u * i + 3u];
  }
  for(unsigned i = 16; i < 64u; i++){
    uint32_t s0 = rotr32(w[i - 15u], 7) ^ rotr32(w[i - 15u], 18) ^ (w[i - 15u] >> 3);
    uint32_t s1 = rotr32(w[i - 2u], 17) ^ rotr32(w[i - 2u], 19) ^ (w[i - 2u] >> 10);
    w[i] = w[i - 16u] + s0 + w[i - 7u] + s1;
  }

  uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
  for(unsigned i = 0; i < 64u; i++){
    uint32_t S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
    uint32_t ch = (e & f) ^ (~e & g);
    uint32_t t1 = hh + S1 + ch + kSha256K[i] + w[i];
    uint32_t S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
    uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
    uint32_t t2 = S0 + maj;
    hh = g; g = f; f = e; e = d + t1;
    d = c; c = b; b = a; a = t1 + t2;
  }
  h[0] += a; h[1] += b; h[2] += c; h[3] += d;
  h[4] += e; h[5] += f; h[6] += g; h[7] += hh;

  // The message schedule carries key material in HMAC (the working variables
  // live in registers / are overwritten by the next call).
  wifi_hotspot_wipe(w, sizeof(w));
}

void wifi_hotspot_sha256_init(wifi_hotspot_sha256_t* ctx){
  static const uint32_t kInit[8] = {
    0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
    0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u,
  };
  memcpy(ctx->h, kInit, sizeof(kInit));
  ctx->totalLen = 0u;
  ctx->blockLen = 0u;
  memset(ctx->block, 0, sizeof(ctx->block));
}

void wifi_hotspot_sha256_update(wifi_hotspot_sha256_t* ctx, const uint8_t* data, size_t len){
  ctx->totalLen += len;
  while(len > 0u){
    size_t take = WIFI_HOTSPOT_SHA256_BLOCK - ctx->blockLen;
    if(take > len) take = len;
    memcpy(&ctx->block[ctx->blockLen], data, take);
    ctx->blockLen += take;
    data += take;
    len -= take;
    if(ctx->blockLen == WIFI_HOTSPOT_SHA256_BLOCK){
      sha256_compress(ctx->h, ctx->block);
      ctx->blockLen = 0u;
    }
  }
}

void wifi_hotspot_sha256_final(wifi_hotspot_sha256_t* ctx, uint8_t out[WIFI_HOTSPOT_SHA256_LEN]){
  const uint64_t bitLen = ctx->totalLen * 8u;
  ctx->block[ctx->blockLen++] = 0x80u;
  if(ctx->blockLen > WIFI_HOTSPOT_SHA256_BLOCK - 8u){
    memset(&ctx->block[ctx->blockLen], 0, WIFI_HOTSPOT_SHA256_BLOCK - ctx->blockLen);
    sha256_compress(ctx->h, ctx->block);
    ctx->blockLen = 0u;
  }
  memset(&ctx->block[ctx->blockLen], 0, WIFI_HOTSPOT_SHA256_BLOCK - 8u - ctx->blockLen);
  for(unsigned i = 0; i < 8u; i++){
    ctx->block[WIFI_HOTSPOT_SHA256_BLOCK - 1u - i] = (uint8_t)(bitLen >> (8u * i));
  }
  sha256_compress(ctx->h, ctx->block);
  for(unsigned i = 0; i < 8u; i++){
    out[4u * i]      = (uint8_t)(ctx->h[i] >> 24);
    out[4u * i + 1u] = (uint8_t)(ctx->h[i] >> 16);
    out[4u * i + 2u] = (uint8_t)(ctx->h[i] >> 8);
    out[4u * i + 3u] = (uint8_t)(ctx->h[i]);
  }
  wifi_hotspot_wipe(ctx, sizeof(*ctx));
}

void wifi_hotspot_sha256(const uint8_t* data, size_t len, uint8_t out[WIFI_HOTSPOT_SHA256_LEN]){
  wifi_hotspot_sha256_t ctx;
  wifi_hotspot_sha256_init(&ctx);
  wifi_hotspot_sha256_update(&ctx, data, len);
  wifi_hotspot_sha256_final(&ctx, out);  // wipes ctx
}

/* ------------------------------------------------------------ HMAC-SHA256 */

void wifi_hotspot_hmac_sha256(const uint8_t* key, size_t keyLen,
                              const uint8_t* msg, size_t msgLen,
                              uint8_t out[WIFI_HOTSPOT_SHA256_LEN]){
  uint8_t k0[WIFI_HOTSPOT_SHA256_BLOCK];
  uint8_t pad[WIFI_HOTSPOT_SHA256_BLOCK];
  uint8_t inner[WIFI_HOTSPOT_SHA256_LEN];
  wifi_hotspot_sha256_t ctx;

  memset(k0, 0, sizeof(k0));
  if(keyLen > WIFI_HOTSPOT_SHA256_BLOCK){
    wifi_hotspot_sha256(key, keyLen, k0);
  } else if(keyLen > 0u){
    memcpy(k0, key, keyLen);
  }

  for(unsigned i = 0; i < WIFI_HOTSPOT_SHA256_BLOCK; i++) pad[i] = (uint8_t)(k0[i] ^ 0x36u);
  wifi_hotspot_sha256_init(&ctx);
  wifi_hotspot_sha256_update(&ctx, pad, sizeof(pad));
  wifi_hotspot_sha256_update(&ctx, msg, msgLen);
  wifi_hotspot_sha256_final(&ctx, inner);

  for(unsigned i = 0; i < WIFI_HOTSPOT_SHA256_BLOCK; i++) pad[i] = (uint8_t)(k0[i] ^ 0x5cu);
  wifi_hotspot_sha256_init(&ctx);
  wifi_hotspot_sha256_update(&ctx, pad, sizeof(pad));
  wifi_hotspot_sha256_update(&ctx, inner, sizeof(inner));
  wifi_hotspot_sha256_final(&ctx, out);

  wifi_hotspot_wipe(k0, sizeof(k0));
  wifi_hotspot_wipe(pad, sizeof(pad));
  wifi_hotspot_wipe(inner, sizeof(inner));
}

/* ------------------------------------------------------------ Credentials */

void wifi_hotspot_key_fingerprint(const uint8_t key[WIFI_HOTSPOT_KEY_LEN],
                                  char out[WIFI_HOTSPOT_KEY_FP_SIZE]){
  static const char kHex[] = "0123456789ABCDEF";
  static const char kContext[] = WIFI_HOTSPOT_KEY_FP_CONTEXT;
  wifi_hotspot_sha256_t ctx;
  uint8_t digest[WIFI_HOTSPOT_SHA256_LEN];
  wifi_hotspot_sha256_init(&ctx);
  wifi_hotspot_sha256_update(&ctx, (const uint8_t*)kContext, sizeof(kContext) - 1u);
  wifi_hotspot_sha256_update(&ctx, key, WIFI_HOTSPOT_KEY_LEN);
  wifi_hotspot_sha256_final(&ctx, digest);  // wipes ctx (it held the key)
  for(unsigned i = 0; i < 4u; i++){
    out[2u * i]      = kHex[digest[i] >> 4];
    out[2u * i + 1u] = kHex[digest[i] & 0x0Fu];
  }
  out[8] = '\0';
  wifi_hotspot_wipe(digest, sizeof(digest));
}

bool wifi_hotspot_mac_plausible(const uint8_t mac[WIFI_HOTSPOT_MAC_LEN]){
  bool allZero = true;
  bool allOnes = true;
  for(unsigned i = 0; i < WIFI_HOTSPOT_MAC_LEN; i++){
    if(mac[i] != 0x00u) allZero = false;
    if(mac[i] != 0xFFu) allOnes = false;
  }
  if(allZero || allOnes) return false;
  return (mac[0] & 0x01u) == 0u;  // unicast
}

void wifi_hotspot_cred_derive(const uint8_t key[WIFI_HOTSPOT_KEY_LEN],
                              const uint8_t mac[WIFI_HOTSPOT_MAC_LEN],
                              char ssid[WIFI_HOTSPOT_SSID_SIZE],
                              char password[WIFI_HOTSPOT_PASS_SIZE]){
  static const char kHex[] = "0123456789ABCDEF";
  static const char kAlphabet[] = WIFI_HOTSPOT_ALPHABET;
  static const char kPrefix[] = WIFI_HOTSPOT_SSID_PREFIX;
  static const char kContext[] = WIFI_HOTSPOT_CONTEXT;
  const size_t contextLen = sizeof(kContext) - 1u;  // no NUL

  // SSID: prefix + "%02X%02X" of mac[4], mac[5]
  size_t n = sizeof(kPrefix) - 1u;
  memcpy(ssid, kPrefix, n);
  ssid[n++] = kHex[mac[4] >> 4];
  ssid[n++] = kHex[mac[4] & 0x0Fu];
  ssid[n++] = kHex[mac[5] >> 4];
  ssid[n++] = kHex[mac[5] & 0x0Fu];
  ssid[n] = '\0';

  // digest = HMAC-SHA256(key, context + mac)
  uint8_t msg[sizeof(kContext) - 1u + WIFI_HOTSPOT_MAC_LEN];
  memcpy(msg, kContext, contextLen);
  memcpy(&msg[contextLen], mac, WIFI_HOTSPOT_MAC_LEN);
  uint8_t digest[WIFI_HOTSPOT_SHA256_LEN];
  wifi_hotspot_hmac_sha256(key, WIFI_HOTSPOT_KEY_LEN, msg, sizeof(msg), digest);

  // First 60 bits, big-endian; 12 characters of 5 bits.
  uint64_t bits = 0u;
  for(unsigned i = 0; i < 8u; i++){
    bits = (bits << 8) | digest[i];
  }
  bits >>= 4;
  char chars[12];
  for(unsigned i = 0; i < 12u; i++){
    chars[i] = kAlphabet[(bits >> (55u - 5u * i)) & 0x1Fu];
  }

  // "XXXX-XXXX-XXXX"
  size_t p = 0u;
  for(unsigned i = 0; i < 12u; i++){
    if(i == 4u || i == 8u) password[p++] = '-';
    password[p++] = chars[i];
  }
  password[p] = '\0';

  wifi_hotspot_wipe(digest, sizeof(digest));
  wifi_hotspot_wipe(&bits, sizeof(bits));
  wifi_hotspot_wipe(chars, sizeof(chars));
}
