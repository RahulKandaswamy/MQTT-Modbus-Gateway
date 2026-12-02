#ifndef WEB_BODY_H
#define WEB_BODY_H

/**
 * @file web_body.h
 * @brief What the web server does with a request body (ISS-034): read it
 *        (bounded, web_recv), refuse it, or reply without reading it, and
 *        when the connection must be closed afterwards.
 *
 * The rule behind every decision here: a handler that returns ESP_OK with
 * unread body bytes hands them to httpd's own drain (httpd_req_delete), which
 * reads 32 bytes per recv() with no overall limit, so a client trickling
 * bytes holds the single httpd task. Whenever bytes are left unread, the
 * connection is closed instead (the handler returns ESP_FAIL, which skips
 * that drain). The firmware adapters in web_server.cpp only map these
 * decisions to PsychicHttp calls.
 *
 * Host-testable: no Arduino / ESP-IDF dependencies.
 */

#include <stdbool.h>
#include <stddef.h>

#include "web_recv.h"

/* Routes that take no body still read and drop a small stray one (a client
 * that posts "{}" to /api/reboot), so their reply is not lost to a reset
 * connection; anything larger is refused with 413 and the connection
 * closed. */
#define WEB_BODY_IGNORED_MAX 1024u

/* What a route does with a request body. */
typedef enum {
  WEB_BODY_REFUSE = 0,  /* never read: reply, then close if there is a body
                           (not-found / captive-portal redirect) */
  WEB_BODY_IGNORE,      /* read and dropped, up to WEB_BODY_IGNORED_MAX */
  WEB_BODY_KEEP         /* read into a buffer, up to maxBytes */
} web_body_mode_t;

typedef enum {
  WEB_BODY_ACT_READ = 0,      /* read all contentLength bytes (bounded), then
                                 reply; see web_body_recv_done */
  WEB_BODY_ACT_REPLY_NO_READ, /* reply without reading; then close if
                                 web_body_close_after_reply(len, 0) */
  WEB_BODY_ACT_TOO_LARGE      /* 413 without reading; always close */
} web_body_action_t;

/* Decision for a request with Content-Length contentLength:
 *   REFUSE                         -> REPLY_NO_READ
 *   IGNORE, len <= IGNORED_MAX     -> READ (maxBytes is not used)
 *   KEEP,   len <= maxBytes        -> READ
 *   otherwise                      -> TOO_LARGE */
web_body_action_t web_body_plan(web_body_mode_t mode, size_t contentLength, size_t maxBytes);

/* After a reply: must the connection be closed (return ESP_FAIL)? True when
 * body bytes are left unread (bytesRead < contentLength), so httpd does not
 * drain them. Also the rule for the basic-auth 401 (nothing read). */
bool web_body_close_after_reply(size_t contentLength, size_t bytesRead);

/* After reading a body with web_recv. Returns true if the route may run
 * (OK: every byte read; keep the connection). Otherwise the connection must
 * be closed (ESP_FAIL) and *code (may be NULL) is the reply to try first, 0
 * for none (peer closed, or a sink refusal the caller reports itself); the
 * body is written to out (may be NULL) as by web_recv_error_reply. */
bool web_body_recv_done(web_recv_result_t res, char* out, size_t outSize, int* code);

#endif
