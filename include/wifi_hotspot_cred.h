#ifndef WIFI_HOTSPOT_CRED_H
#define WIFI_HOTSPOT_CRED_H

/**
 * @file wifi_hotspot_cred.h
 * @brief Per-unit setup hotspot SSID and password (ISS-020, ADR 0020).
 *
 * Pure code (no Arduino, no mbedtls): the same SHA-256 / HMAC implementation
 * runs in the firmware and in the native tests, so the tests prove the
 * firmware. Must match scripts/hotspot_password.py exactly:
 *
 *   SSID     = "Xpredict_Gateway_" + "%02X%02X" of mac[4], mac[5]
 *   digest   = HMAC-SHA256(key[32], "xiot-hotspot-v1" (15 bytes, no NUL) + mac[6])
 *   bits     = big-endian uint64 of digest[0..7] >> 4 (the first 60 bits)
 *   char i   = ALPHABET[(bits >> (55 - 5*i)) & 0x1F], i = 0..11
 *   password = "XXXX-XXXX-XXXX"
 *   ALPHABET = "0123456789ABCDEFGHJKMNPQRSTVWXYZ" (Crockford base32, no I/L/O/U)
 *
 * mac is the factory (eFuse base) MAC in printed order AA:BB:CC:DD:EE:FF,
 * not the soft-AP MAC (base + 1).
 */

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#define WIFI_HOTSPOT_KEY_LEN 32u
#define WIFI_HOTSPOT_MAC_LEN 6u
#define WIFI_HOTSPOT_SSID_PREFIX "Xpredict_Gateway_"
/* "Xpredict_Gateway_" (17) + 4 hex digits + NUL. */
#define WIFI_HOTSPOT_SSID_SIZE 22u
/* "XXXX-XXXX-XXXX" (14) + NUL. WPA2 needs 8..63 characters. */
#define WIFI_HOTSPOT_PASS_SIZE 15u
#define WIFI_HOTSPOT_CONTEXT "xiot-hotspot-v1"
#define WIFI_HOTSPOT_ALPHABET "0123456789ABCDEFGHJKMNPQRSTVWXYZ"

#define WIFI_HOTSPOT_SHA256_LEN 32u
#define WIFI_HOTSPOT_SHA256_BLOCK 64u

static_assert(sizeof(WIFI_HOTSPOT_SSID_PREFIX) - 1u + 4u + 1u == WIFI_HOTSPOT_SSID_SIZE,
              "SSID buffer: prefix + 4 hex digits + NUL");
static_assert(WIFI_HOTSPOT_SSID_SIZE - 1u <= 32u, "an SSID has at most 32 bytes");
static_assert(WIFI_HOTSPOT_PASS_SIZE - 1u >= 8u && WIFI_HOTSPOT_PASS_SIZE - 1u <= 63u,
              "WPA2 passphrase is 8..63 characters");
static_assert(sizeof(WIFI_HOTSPOT_CONTEXT) - 1u == 15u, "context is 15 ASCII bytes, no NUL");
static_assert(sizeof(WIFI_HOTSPOT_ALPHABET) - 1u == 32u, "5 bits per character");

/**
 * Derives the hotspot SSID and password. Deterministic: the same key and MAC
 * always give the same output. Intermediate buffers (padded key, inner hash,
 * digest) are wiped before returning. Never fails (any 6 bytes are accepted;
 * check the MAC with wifi_hotspot_mac_plausible() first).
 */
void wifi_hotspot_cred_derive(const uint8_t key[WIFI_HOTSPOT_KEY_LEN],
                              const uint8_t mac[WIFI_HOTSPOT_MAC_LEN],
                              char ssid[WIFI_HOTSPOT_SSID_SIZE],
                              char password[WIFI_HOTSPOT_PASS_SIZE]);

/**
 * false for a MAC that cannot be a factory MAC: all zero, all 0xFF, or
 * multicast (bit 0 of mac[0]). Such a value means the eFuse read went wrong;
 * a password derived from it would be shared by every unit with the same fault.
 */
bool wifi_hotspot_mac_plausible(const uint8_t mac[WIFI_HOTSPOT_MAC_LEN]);

#define WIFI_HOTSPOT_KEY_FP_CONTEXT "xiot-key-fp"
/* 8 upper-case hex characters + NUL. */
#define WIFI_HOTSPOT_KEY_FP_SIZE 9u
static_assert(sizeof(WIFI_HOTSPOT_KEY_FP_CONTEXT) - 1u == 11u, "fingerprint context is 11 ASCII bytes, no NUL");

/**
 * Key fingerprint, not secret: the first 4 bytes of
 * SHA-256("xiot-key-fp" (11 bytes, no NUL) + key[32]) as 8 upper-case hex
 * characters. Shows which key a unit was built with (boot log) and matches
 * scripts/hotspot_key_embed.py and scripts/hotspot_password.py.
 */
void wifi_hotspot_key_fingerprint(const uint8_t key[WIFI_HOTSPOT_KEY_LEN],
                                  char out[WIFI_HOTSPOT_KEY_FP_SIZE]);

/** Overwrites n bytes with zeros; not removed by the optimiser. */
void wifi_hotspot_wipe(void* p, size_t n);

/* --- SHA-256 (FIPS 180-4) and HMAC-SHA256 (RFC 2104), exposed for the tests --- */

typedef struct {
  uint32_t h[8];
  uint64_t totalLen;  // bytes hashed so far
  uint8_t block[WIFI_HOTSPOT_SHA256_BLOCK];
  size_t blockLen;
} wifi_hotspot_sha256_t;

void wifi_hotspot_sha256_init(wifi_hotspot_sha256_t* ctx);
void wifi_hotspot_sha256_update(wifi_hotspot_sha256_t* ctx, const uint8_t* data, size_t len);
/* Writes the digest and wipes the context. */
void wifi_hotspot_sha256_final(wifi_hotspot_sha256_t* ctx, uint8_t out[WIFI_HOTSPOT_SHA256_LEN]);

void wifi_hotspot_sha256(const uint8_t* data, size_t len, uint8_t out[WIFI_HOTSPOT_SHA256_LEN]);

/* Any key length (keys longer than 64 bytes are hashed first). Wipes its
 * intermediates. */
void wifi_hotspot_hmac_sha256(const uint8_t* key, size_t keyLen,
                              const uint8_t* msg, size_t msgLen,
                              uint8_t out[WIFI_HOTSPOT_SHA256_LEN]);

#endif
