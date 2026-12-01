#include "web_portal.h"

#include <string.h>

/* RFC 1952 header fields. */
#define GZIP_ID1 0x1fu
#define GZIP_ID2 0x8bu
#define GZIP_CM_DEFLATE 0x08u
#define GZIP_FLG_RESERVED 0xe0u

bool web_portal_gzip_valid(const uint8_t* data, size_t len, uint32_t expectedSize) {
  if (data == NULL || len < WEB_PORTAL_GZIP_MIN_LEN) return false;
  if (data[0] != GZIP_ID1 || data[1] != GZIP_ID2) return false;
  if (data[2] != GZIP_CM_DEFLATE) return false;
  if ((data[3] & GZIP_FLG_RESERVED) != 0) return false;
  const uint8_t* isize = data + len - 4;
  uint32_t size = (uint32_t)isize[0] | ((uint32_t)isize[1] << 8) | ((uint32_t)isize[2] << 16) |
                  ((uint32_t)isize[3] << 24);
  return size == expectedSize;
}

void web_portal_reply(const web_portal_asset_t* asset, web_portal_reply_t* out) {
  if (out == NULL) return;
  out->cacheControl = WEB_PORTAL_CACHE_CONTROL;
  if (asset != NULL && web_portal_gzip_valid(asset->gz, asset->gzLen, asset->htmlLen)) {
    out->code = 200;
    out->contentType = WEB_PORTAL_CONTENT_TYPE;
    out->contentEncoding = WEB_PORTAL_CONTENT_ENCODING;
    out->body = asset->gz;
    out->bodyLen = asset->gzLen;
    return;
  }
  out->code = 500;
  out->contentType = "text/plain";
  out->contentEncoding = NULL;
  out->body = (const uint8_t*)WEB_PORTAL_MISSING_MSG;
  out->bodyLen = strlen(WEB_PORTAL_MISSING_MSG);
}
