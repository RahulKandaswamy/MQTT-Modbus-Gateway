#include "web_recv.h"

#include <stdio.h>
#include <string.h>

void web_recv_init(web_recv_t* r, web_recv_fn_t recv, void* recvCtx, web_recv_clock_fn_t now,
                   void* clockCtx, uint32_t deadlineMs, uint32_t maxTimeouts) {
  if (r == NULL) return;
  r->recv = recv;
  r->recvCtx = recvCtx;
  r->now = now;
  r->clockCtx = clockCtx;
  r->deadlineMs = deadlineMs;
  r->maxTimeouts = maxTimeouts;
  r->startMs = (now != NULL) ? now(clockCtx) : 0;
}

web_recv_result_t web_recv_body(web_recv_t* r, size_t total, uint8_t* buf, size_t bufSize,
                                web_recv_sink_fn_t sink, void* sinkCtx, size_t* received) {
  if (received != NULL) *received = 0;
  if (total == 0) return WEB_RECV_OK;
  if (r == NULL || r->recv == NULL || r->now == NULL || buf == NULL || bufSize == 0) {
    return WEB_RECV_FAIL;
  }

  const uint32_t maxTimeouts = (r->maxTimeouts == 0) ? 1u : r->maxTimeouts;
  size_t got = 0;        // bytes taken from the socket
  size_t fill = 0;       // bytes in buf not yet handed to the sink
  uint64_t index = 0;    // body offset of buf[0]
  uint32_t timeouts = 0; // consecutive

  while (got < total) {
    if ((uint32_t)(r->now(r->clockCtx) - r->startMs) >= r->deadlineMs) {
      if (received != NULL) *received = got;
      return WEB_RECV_DEADLINE;
    }
    if (fill == bufSize) fill = 0;  // sink == NULL and the body is larger: discard
    size_t want = total - got;
    if (want > bufSize - fill) want = bufSize - fill;

    int n = r->recv(r->recvCtx, (char*)buf + fill, want);
    if (n == WEB_RECV_IO_TIMEOUT) {
      if (++timeouts >= maxTimeouts) {
        if (received != NULL) *received = got;
        return WEB_RECV_TIMEOUT;
      }
      continue;
    }
    if (n <= 0 || (size_t)n > want) {
      if (received != NULL) *received = got;
      return (n == 0) ? WEB_RECV_CLOSED : WEB_RECV_FAIL;
    }

    timeouts = 0;
    got += (size_t)n;
    fill += (size_t)n;
    if (received != NULL) *received = got;

    bool final = (got == total);
    if (sink != NULL && (fill == bufSize || final)) {
      if (!sink(sinkCtx, index, buf, fill, final)) return WEB_RECV_SINK_ERROR;
      index += fill;
      fill = 0;
    }
  }
  return WEB_RECV_OK;
}

const char* web_recv_result_name(web_recv_result_t res) {
  switch (res) {
    case WEB_RECV_OK:
      return "ok";
    case WEB_RECV_CLOSED:
      return "closed by the client";
    case WEB_RECV_TIMEOUT:
      return "timeout";
    case WEB_RECV_DEADLINE:
      return "deadline passed";
    case WEB_RECV_FAIL:
      return "socket error";
    case WEB_RECV_SINK_ERROR:
      return "refused";
  }
  return "unknown";
}

int web_recv_error_reply(web_recv_result_t res, char* out, size_t outSize) {
  int code;
  const char* message;
  switch (res) {
    case WEB_RECV_TIMEOUT:
    case WEB_RECV_DEADLINE:
      code = 408;
      message = "Request body not received in time";
      break;
    case WEB_RECV_FAIL:
      code = 400;
      message = "Request body incomplete";
      break;
    default:  // OK, SINK_ERROR: not a transport failure; CLOSED: nobody to answer
      return 0;
  }
  if (out != NULL && outSize > 0) {
    int n = snprintf(out, outSize, "{\"status\":\"error\",\"message\":\"%s\"}", message);
    if (n < 0 || (size_t)n >= outSize) out[0] = '\0';
  }
  return code;
}
