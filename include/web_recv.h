#ifndef WEB_RECV_H
#define WEB_RECV_H

/**
 * @file web_recv.h
 * @brief Bounded receive loop for HTTP request bodies (ISS-034).
 *
 * PsychicHttp 3.1.2's own body loops (PsychicRequest::loadBody, the upload
 * handler, the multipart parser) retry a recv() timeout forever and do not
 * treat 0 (peer closed) as an end, so one stalled client could hold the
 * single httpd task, and with it the portal and every route, until a reboot.
 * The web server therefore never lets the library read a body: every route
 * reads it through this loop.
 *
 * Rules:
 *   - recv() returning 0: the peer closed. Ends at once (CLOSED).
 *   - recv() timing out: retried, but the maxTimeouts-th timeout in a row
 *     ends the body (TIMEOUT); the counter resets whenever bytes arrive.
 *     With the httpd socket timeout of WEB_RECV_SOCKET_TIMEOUT_S that is
 *     maxTimeouts x 5 s of silence.
 *   - an overall deadline per request (deadlineMs from web_recv_init, shared
 *     by every web_recv_body call on the same web_recv_t), so a client that
 *     sends one byte every few seconds cannot hold the task either
 *     (DEADLINE). It is checked before every recv(); one recv() may still
 *     block for one socket timeout after it.
 *   - any other negative result: socket error (FAIL).
 *
 * The bytes are collected in the caller's buffer and handed to a sink each
 * time the buffer is full and once at the end, so a tag upload can stream
 * them in chunks to flash and a small body can be read in one piece.
 *
 * Host-testable: no Arduino / ESP-IDF dependencies. The firmware passes an
 * adapter around httpd_req_recv() that maps HTTPD_SOCK_ERR_TIMEOUT to
 * WEB_RECV_IO_TIMEOUT and every other negative code to WEB_RECV_IO_FAIL, and
 * a millisecond clock (esp_timer); tests pass fakes.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* httpd socket receive timeout (httpd_config_t.recv_wait_timeout, seconds),
 * set explicitly by web_server_init so the budget below is ours. */
#define WEB_RECV_SOCKET_TIMEOUT_S 5u

/* Consecutive recv() timeouts that end a body: 3 x 5 s = 15 s without a byte. A
 * phone on a weak hotspot can stall for a few seconds; 15 s of silence is a
 * dead or stuck client. */
#define WEB_RECV_MAX_CONSECUTIVE_TIMEOUTS 3u

/* Overall time to receive one request body. The largest body is a 256 KB
 * tag file: 60 s needs about 4.4 KB/s (35 kbit/s), which a weak hotspot
 * still delivers. A slower client is refused rather than holding the httpd
 * task (and the config upload lock) any longer. The budget is wall time from
 * web_recv_init, so it also covers the time spent in the sink: during a tag
 * upload that is the flash writes of the temp file (about 1-3 s for 256 KB),
 * which leaves about 57 s for the network. */
#define WEB_RECV_BODY_DEADLINE_MS 60000u

/* Results of the recv function (besides > 0 = bytes received, 0 = closed). */
#define WEB_RECV_IO_TIMEOUT (-3) /* no byte within the socket timeout */
#define WEB_RECV_IO_FAIL (-1)    /* any other error: socket broken */

/* Receives up to len bytes into buf. Returns the count (> 0, at most len),
 * 0 if the peer closed, WEB_RECV_IO_TIMEOUT, or another negative value. */
typedef int (*web_recv_fn_t)(void* ctx, char* buf, size_t len);

/* Monotonic milliseconds (may wrap; only differences are used). */
typedef uint32_t (*web_recv_clock_fn_t)(void* ctx);

/* Receives the collected bytes: index = offset of data in the body, final =
 * this is the last piece (index + len == total). Return false to stop
 * receiving (SINK_ERROR); the rest of the body is then left unread. */
typedef bool (*web_recv_sink_fn_t)(void* ctx, uint64_t index, const uint8_t* data, size_t len,
                                   bool final);

typedef enum {
  WEB_RECV_OK = 0,      /* all `total` bytes received (and accepted by the sink) */
  WEB_RECV_CLOSED,      /* recv() returned 0: the peer closed the connection */
  WEB_RECV_TIMEOUT,     /* maxTimeouts consecutive recv() timeouts */
  WEB_RECV_DEADLINE,    /* the overall deadline passed */
  WEB_RECV_FAIL,        /* socket error, or invalid arguments */
  WEB_RECV_SINK_ERROR   /* the sink returned false */
} web_recv_result_t;

/* One request's receive state. Fill with web_recv_init. */
typedef struct {
  web_recv_fn_t recv;
  void* recvCtx;
  web_recv_clock_fn_t now;
  void* clockCtx;
  uint32_t startMs;     /* now() at web_recv_init */
  uint32_t deadlineMs;  /* overall budget from startMs */
  uint32_t maxTimeouts; /* this many consecutive timeouts end the body (0 counts as 1) */
} web_recv_t;

/* Sets up *r for one request and starts its deadline (reads the clock).
 * No-op if r is NULL. */
void web_recv_init(web_recv_t* r, web_recv_fn_t recv, void* recvCtx, web_recv_clock_fn_t now,
                   void* clockCtx, uint32_t deadlineMs, uint32_t maxTimeouts);

/* Receives exactly `total` bytes through buf (bufSize bytes):
 *   - sink != NULL: sink is called each time buf is full and once with the
 *     final piece (never with len 0; never for total 0).
 *   - sink == NULL: the bytes stay in buf. If bufSize >= total the whole body
 *     is in buf[0..total); otherwise buf is reused and the body is discarded
 *     (used to drain a body nobody needs).
 * total 0 returns OK without calling recv() or the sink.
 * *received (may be NULL) = bytes taken from the socket (also on errors).
 * Returns FAIL without reading if r, r->recv, r->now or buf is NULL or
 * bufSize is 0 (unless total is 0), or if recv() reports more bytes than
 * asked for. */
web_recv_result_t web_recv_body(web_recv_t* r, size_t total, uint8_t* buf, size_t bufSize,
                                web_recv_sink_fn_t sink, void* sinkCtx, size_t* received);

/* Short name for logs ("ok", "closed", "timeout", ...). */
const char* web_recv_result_name(web_recv_result_t res);

/* Reply for a body that could not be received (JSON with "status" and
 * "message", NUL-terminated in out; "" if it does not fit):
 *   TIMEOUT, DEADLINE  408 "Request body not received in time"
 *   FAIL               400 "Request body incomplete"
 *   CLOSED             0: nobody to reply to (out untouched)
 *   OK, SINK_ERROR     0: not a transport failure (out untouched)
 * After a non-zero code the caller closes the connection (the rest of the
 * body is unread). Returns the HTTP status code, or 0. */
int web_recv_error_reply(web_recv_result_t res, char* out, size_t outSize);

#endif
