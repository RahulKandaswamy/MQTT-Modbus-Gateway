#ifndef WEB_PORTAL_H
#define WEB_PORTAL_H

/**
 * @file web_portal.h
 * @brief The web portal page built into the firmware (ADR 0006, ISS-029).
 *
 * GET / serves the portal from the firmware image, never from LittleFS, so a
 * formatted or corrupt filesystem cannot take the UI away.
 *
 * Build: portal/embed_portal.py (PlatformIO pre-script of the firmware env)
 * gzips the committed portal build output portal/build/index.html
 * deterministically and writes the header web_portal_gz.h into the build
 * directory; src/web_portal_asset.cpp includes it and provides
 * web_portal_asset(). Nothing generated is committed.
 *
 * The functions below except web_portal_asset() are host-testable: no
 * Arduino / PsychicHttp / LittleFS dependencies.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Response headers of GET / for the built-in page. */
#define WEB_PORTAL_CONTENT_TYPE "text/html; charset=utf-8"
#define WEB_PORTAL_CONTENT_ENCODING "gzip"
#define WEB_PORTAL_CACHE_CONTROL "no-cache"

/* Body of the 500 reply if the built-in page is missing or corrupt (cannot
 * happen with a normal build: the build fails without the portal). */
#define WEB_PORTAL_MISSING_MSG "Portal page missing from this firmware build"

/* Smallest complete gzip member: 10-byte header, 2-byte empty deflate
 * block, 8-byte trailer (CRC32, ISIZE). */
#define WEB_PORTAL_GZIP_MIN_LEN 20u

typedef struct {
  const uint8_t* gz;       /* gzip member, in flash (rodata) */
  size_t gzLen;            /* bytes of gz */
  uint32_t htmlLen;        /* size of the page before compression */
  const char* htmlSha256;  /* first 12 hex digits of SHA-256 of the page (logs) */
} web_portal_asset_t;

/* The page built into this firmware. Never NULL. Firmware only
 * (src/web_portal_asset.cpp, not compiled in the native test env). */
const web_portal_asset_t* web_portal_asset(void);

/* Cheap sanity check of a gzip member (no decompression): data not NULL,
 * len >= WEB_PORTAL_GZIP_MIN_LEN, magic 1f 8b, CM 8 (deflate), reserved FLG
 * bits zero, and the trailer's ISIZE (little-endian, last 4 bytes) equals
 * expectedSize (catches a truncated or mismatched asset). */
bool web_portal_gzip_valid(const uint8_t* data, size_t len, uint32_t expectedSize);

typedef struct {
  int code;                     /* 200, or 500 if the asset is unusable */
  const char* contentType;      /* never NULL */
  const char* contentEncoding;  /* NULL: no Content-Encoding header */
  const char* cacheControl;     /* never NULL */
  const uint8_t* body;          /* not copied: static storage (flash or a literal) */
  size_t bodyLen;
} web_portal_reply_t;

/* Reply for GET /: the gzip asset with WEB_PORTAL_CONTENT_TYPE,
 * WEB_PORTAL_CONTENT_ENCODING and WEB_PORTAL_CACHE_CONTROL if
 * web_portal_gzip_valid(asset->gz, asset->gzLen, asset->htmlLen); otherwise
 * 500 text/plain WEB_PORTAL_MISSING_MSG (no Content-Encoding). asset NULL is
 * unusable. No-op if out is NULL. */
void web_portal_reply(const web_portal_asset_t* asset, web_portal_reply_t* out);

#endif
