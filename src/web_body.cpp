#include "web_body.h"

web_body_action_t web_body_plan(web_body_mode_t mode, size_t contentLength, size_t maxBytes) {
  switch (mode) {
    case WEB_BODY_REFUSE:
      return WEB_BODY_ACT_REPLY_NO_READ;
    case WEB_BODY_IGNORE:
      return (contentLength <= WEB_BODY_IGNORED_MAX) ? WEB_BODY_ACT_READ : WEB_BODY_ACT_TOO_LARGE;
    case WEB_BODY_KEEP:
      return (contentLength <= maxBytes) ? WEB_BODY_ACT_READ : WEB_BODY_ACT_TOO_LARGE;
  }
  return WEB_BODY_ACT_TOO_LARGE;  // unknown mode: never read
}

bool web_body_close_after_reply(size_t contentLength, size_t bytesRead) {
  return bytesRead < contentLength;
}

bool web_body_recv_done(web_recv_result_t res, char* out, size_t outSize, int* code) {
  int c = (res == WEB_RECV_OK) ? 0 : web_recv_error_reply(res, out, outSize);
  if (code != NULL) *code = c;
  return res == WEB_RECV_OK;
}
