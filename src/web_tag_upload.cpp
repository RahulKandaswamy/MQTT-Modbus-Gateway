#include "web_tag_upload.h"

#include <string.h>

static void clear_request(web_tag_upload_t* u) {
  u->id = 0;
  u->begun = false;
  u->complete = false;
  u->next = 0;
  u->err = WEB_TAG_UPLOAD_ERR_NONE;
  u->errStatus = SYS_OK;
}

static void fail(web_tag_upload_t* u, web_tag_upload_err_t err, sys_status_t status) {
  if (u->err == WEB_TAG_UPLOAD_ERR_NONE) {
    u->err = err;
    u->errStatus = status;
  }
}

static char lower_ascii(char c) {
  return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
}

bool web_tag_upload_is_multipart(const char* contentType) {
  if (contentType == NULL) return false;
  while (*contentType == ' ' || *contentType == '\t') contentType++;
  static const char kPrefix[] = "multipart/";
  for (size_t i = 0; i < sizeof(kPrefix) - 1; i++) {
    if (lower_ascii(contentType[i]) != kPrefix[i]) return false;  // also stops at the NUL
  }
  return true;
}

int web_tag_upload_multipart_reply(char* out, size_t outSize) {
  if (out == NULL || outSize == 0) return 415;
  static const char kHead[] = "{\"status\":\"error\",\"message\":\"";
  static const char kTail[] = "\"}";
  static const char kMsg[] = WEB_TAG_UPLOAD_MSG_MULTIPART;
  size_t n = 0;
  bool fits = true;
  // head + message with '"' and '\' escaped + tail + NUL
  for (const char* p = kHead; *p != '\0' && fits; p++) {
    if (n + 1 < outSize) out[n++] = *p; else fits = false;
  }
  for (const char* p = kMsg; *p != '\0' && fits; p++) {
    if (*p == '"' || *p == '\\') {
      if (n + 2 < outSize) { out[n++] = '\\'; out[n++] = *p; } else fits = false;
    } else {
      if (n + 1 < outSize) out[n++] = *p; else fits = false;
    }
  }
  for (const char* p = kTail; *p != '\0' && fits; p++) {
    if (n + 1 < outSize) out[n++] = *p; else fits = false;
  }
  out[fits ? n : 0] = '\0';
  return 415;
}

typedef struct {
  web_tag_upload_t* u;
  size_t maxChunk;
} sink_ctx_t;

static bool upload_sink(void* ctx, uint64_t index, const uint8_t* data, size_t len, bool final) {
  sink_ctx_t* s = (sink_ctx_t*)ctx;
  return web_tag_upload_chunk(s->u, index, data, len, final, s->maxChunk);
}

web_recv_result_t web_tag_upload_receive(web_tag_upload_t* u, web_recv_t* r, size_t total,
                                         uint8_t* buf, size_t bufSize, size_t* received) {
  if (received != NULL) *received = 0;
  if (u == NULL || buf == NULL || bufSize == 0) return WEB_RECV_FAIL;
  sink_ctx_t ctx = {u, bufSize};
  size_t got = 0;
  web_recv_result_t res = web_recv_body(r, total, buf, bufSize, upload_sink, &ctx, &got);
  if (res == WEB_RECV_SINK_ERROR) {
    // The upload refused a chunk (its error is recorded in u). Read and drop
    // the rest so the client is still reading when the reply comes.
    size_t rest = 0;
    res = web_recv_body(r, total - got, buf, bufSize, NULL, NULL, &rest);
    got += rest;
  }
  if (received != NULL) *received = got;
  return res;
}

void web_tag_upload_reset(web_tag_upload_t* u, const web_tag_upload_ops_t* ops) {
  if (u == NULL) return;
  // A begun upload whose request never reached finish: end it here so the
  // config lock is not held until the 30 s reclaim.
  if (u->begun && u->ops != NULL) u->ops->discard(u->id);
  clear_request(u);
  u->ops = ops;
  u->ended = WEB_TAG_UPLOAD_END_NONE;
}

bool web_tag_upload_chunk(web_tag_upload_t* u, uint64_t index, const uint8_t* data, size_t len,
                          bool final, size_t maxChunk) {
  if (u == NULL) return false;
  if (u->err != WEB_TAG_UPLOAD_ERR_NONE) return false;  // first error wins, ignore the rest

  // Transport problems (recv() results passed through by the library).
  if ((len == 0 && !final) || len > maxChunk || (data == NULL && len > 0)) {
    fail(u, WEB_TAG_UPLOAD_ERR_STREAM, SYS_ERR_FAIL);
    return false;
  }

  if (!u->begun) {
    if (index != 0) {
      fail(u, WEB_TAG_UPLOAD_ERR_STREAM, SYS_ERR_FAIL);
      return false;
    }
    if (u->ops == NULL) {
      fail(u, WEB_TAG_UPLOAD_ERR_BEGIN, SYS_ERR_FAIL);
      return false;
    }
    uint32_t id = 0;
    sys_status_t rc = u->ops->begin(&id);
    if (rc != SYS_OK) {
      fail(u, WEB_TAG_UPLOAD_ERR_BEGIN, rc);
      return false;
    }
    u->id = id;
    u->begun = true;
    u->next = 0;
  } else if (index == 0) {
    fail(u, WEB_TAG_UPLOAD_ERR_MULTIPLE, SYS_ERR_INVALID_PARAM);  // a second file
    return false;
  } else if (u->complete || index != u->next) {
    fail(u, WEB_TAG_UPLOAD_ERR_STREAM, SYS_ERR_FAIL);
    return false;
  }

  if (len > 0) {
    sys_status_t rc = u->ops->write(u->id, data, len);
    if (rc != SYS_OK) {
      fail(u, WEB_TAG_UPLOAD_ERR_WRITE, rc);
      return false;
    }
    u->next += len;
  }
  if (final) u->complete = true;
  return true;
}

sys_status_t web_tag_upload_finish(web_tag_upload_t* u, bool transportOk, config_status_t* result,
                                   web_config_op_t* op) {
  if (u == NULL || result == NULL || op == NULL) return SYS_ERR_INVALID_PARAM;

  sys_status_t rc;
  web_tag_upload_end_t ended = WEB_TAG_UPLOAD_END_NONE;
  *op = WEB_CONFIG_OP_UPLOAD;
  if (u->begun) {
    if (u->err == WEB_TAG_UPLOAD_ERR_WRITE ||
        (u->err == WEB_TAG_UPLOAD_ERR_NONE && u->complete && transportOk)) {
      // After a failed write the config layer reports the sticky error with
      // its reason and saves nothing.
      rc = u->ops->commit(u->id, result);
      ended = WEB_TAG_UPLOAD_END_COMMIT;
    } else {
      u->ops->discard(u->id);  // SYS_ERR_INVALID_STATE (reclaimed) changes nothing
      ended = WEB_TAG_UPLOAD_END_DISCARD;
      web_config_api_set_fault(result, u->err == WEB_TAG_UPLOAD_ERR_MULTIPLE
                                           ? WEB_TAG_UPLOAD_MSG_MULTIPLE
                                           : WEB_TAG_UPLOAD_MSG_INCOMPLETE);
      rc = SYS_ERR_INVALID_PARAM;
    }
  } else if (u->err == WEB_TAG_UPLOAD_ERR_BEGIN) {
    *op = WEB_CONFIG_OP_UPLOAD_BEGIN;
    memset(result, 0, sizeof(*result));
    rc = u->errStatus;
    if (rc != SYS_ERR_BUSY && rc != SYS_ERR_INVALID_STATE) {
      // SYS_ERR_FAIL (no filesystem, cannot create the temp file) or an
      // unexpected code: report a storage failure with a reason.
      web_config_api_set_fault(result, WEB_TAG_UPLOAD_MSG_BEGIN_FAILED);
      rc = SYS_ERR_FAIL;
    }
  } else {
    bool noData = (u->err == WEB_TAG_UPLOAD_ERR_NONE) && transportOk;
    web_config_api_set_fault(result, noData ? WEB_TAG_UPLOAD_MSG_NO_FILE
                                            : WEB_TAG_UPLOAD_MSG_INCOMPLETE);
    rc = SYS_ERR_INVALID_PARAM;
  }

  clear_request(u);  // keeps ops
  u->ended = ended;
  return rc;
}
