#ifndef WEB_TAG_UPLOAD_H
#define WEB_TAG_UPLOAD_H

/**
 * @file web_tag_upload.h
 * @brief Host-testable bookkeeping of one POST /api/upload-tags request
 *        (ISS-002, ISS-034): receives the raw request body through the
 *        bounded receive loop (web_recv) and turns its chunks into
 *        config_begin_tags_upload / _write / _commit / _discard calls.
 *
 * No Arduino / PsychicHttp dependencies: the config calls go through a
 * web_tag_upload_ops_t table (config_service functions in the firmware,
 * fakes in host tests), the socket through web_recv_t.
 *
 * The file is the raw request body. multipart/form-data is not supported
 * (ISS-034: PsychicHttp's multipart parser cannot end on a closed or
 * stalled connection): web_tag_upload_is_multipart() detects it and the
 * server answers 415 without reading the body.
 *
 * Per request: web_tag_upload_reset() -> web_tag_upload_receive() (or
 * web_tag_upload_chunk() per chunk) -> web_tag_upload_finish() exactly once.
 * Guarantees:
 *   - every successful begin ends in exactly one commit or discard;
 *   - commit only if exactly one file was received completely (in order,
 *     final chunk seen) and every write succeeded, or after a failed write
 *     (the config layer then reports the sticky error and saves nothing);
 *   - the first error stops all further config calls for the request.
 *
 * Chunk rules: `index` is the offset of the chunk in the file, so index 0
 * starts a file; a second index 0 means a second file. A chunk with len 0
 * that is not final, a chunk larger than maxChunk, or data NULL with len > 0
 * is a broken stream (defensive: web_recv never delivers one).
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "config_parse.h"
#include "system_err.h"
#include "web_config_api.h"
#include "web_recv.h"

/* Same signatures and return codes as the config_service functions. */
typedef struct {
  sys_status_t (*begin)(uint32_t* uploadId);
  sys_status_t (*write)(uint32_t uploadId, const uint8_t* data, size_t len);
  sys_status_t (*commit)(uint32_t uploadId, config_status_t* result);
  sys_status_t (*discard)(uint32_t uploadId);
} web_tag_upload_ops_t;

typedef enum {
  WEB_TAG_UPLOAD_ERR_NONE = 0,
  WEB_TAG_UPLOAD_ERR_BEGIN,     /* begin refused (status in errStatus); nothing begun */
  WEB_TAG_UPLOAD_ERR_WRITE,     /* a write failed (status in errStatus); commit reports it */
  WEB_TAG_UPLOAD_ERR_MULTIPLE,  /* more than one file in the request */
  WEB_TAG_UPLOAD_ERR_STREAM     /* chunk out of order, or the connection broke */
} web_tag_upload_err_t;

/* How the last web_tag_upload_finish ended the upload. */
typedef enum {
  WEB_TAG_UPLOAD_END_NONE = 0,  /* nothing was begun */
  WEB_TAG_UPLOAD_END_COMMIT,    /* commit called (config_service logged the outcome) */
  WEB_TAG_UPLOAD_END_DISCARD    /* discarded: refused by the web layer */
} web_tag_upload_end_t;

typedef struct {
  const web_tag_upload_ops_t* ops;
  web_tag_upload_end_t ended;  /* set by finish, cleared by reset */
  uint32_t id;         /* from begin, valid while begun */
  bool begun;          /* holds an upload: must end in one commit or discard */
  bool complete;       /* final chunk of the file seen */
  uint64_t next;       /* expected index of the next chunk */
  web_tag_upload_err_t err;
  sys_status_t errStatus;
} web_tag_upload_t;

/* Fault messages recorded by web_tag_upload_finish for web-side rejections. */
#define WEB_TAG_UPLOAD_MSG_NO_FILE "tag_config.json: no file or an empty file in the request"
#define WEB_TAG_UPLOAD_MSG_MULTIPLE "tag_config.json: more than one file in the request"
#define WEB_TAG_UPLOAD_MSG_INCOMPLETE "tag_config.json: upload incomplete"
#define WEB_TAG_UPLOAD_MSG_BEGIN_FAILED "tag_config.json: cannot start the upload (storage)"

/* Message of the 415 reply to a multipart/form-data upload (plain text; the
 * reply escapes the quotes). */
#define WEB_TAG_UPLOAD_MSG_MULTIPART                                                          \
  "multipart/form-data is not supported: send the file as the raw request body, e.g. curl " \
  "--data-binary @tag_config.json -H \"Content-Type: application/json\" "                  \
  "http://<gateway>/api/upload-tags"

/* True if the Content-Type header (may be NULL: false) names a multipart
 * media type ("multipart/..." after optional spaces, any case). Such a
 * request is refused with web_tag_upload_multipart_reply() and its body is
 * never read. */
bool web_tag_upload_is_multipart(const char* contentType);

/* Body of the reply to a multipart upload (HTTP 415):
 * {"status":"error","message":WEB_TAG_UPLOAD_MSG_MULTIPART}, NUL-terminated
 * ("" if it does not fit; out may be NULL). Returns 415. */
int web_tag_upload_multipart_reply(char* out, size_t outSize);

/* Receives the request body (`total` bytes, Content-Length) through r and
 * feeds it to web_tag_upload_chunk in pieces of up to bufSize bytes (buf is
 * the caller's chunk buffer). Call after web_tag_upload_reset, then call
 * web_tag_upload_finish(u, result == WEB_RECV_OK, ...).
 * When the upload refuses a chunk (begin or write failed), the rest of the
 * body is still read and dropped through r (same deadline), so the client
 * gets the reply instead of a reset connection.
 * Returns the transport result: WEB_RECV_OK when every byte was read
 * (whether or not the upload accepted them), otherwise CLOSED, TIMEOUT,
 * DEADLINE or FAIL: the caller then closes the connection. total 0 is OK
 * with nothing begun (finish reports "no file"). FAIL if u or buf is NULL
 * or bufSize is 0. *received (may be NULL): bytes read from the socket. */
web_recv_result_t web_tag_upload_receive(web_tag_upload_t* u, web_recv_t* r, size_t total,
                                         uint8_t* buf, size_t bufSize, size_t* received);

/* Starts a request. If *u still holds a begun upload (finish was never
 * called), that upload is discarded first. */
void web_tag_upload_reset(web_tag_upload_t* u, const web_tag_upload_ops_t* ops);

/* One chunk of the body. Returns true to keep receiving, false once an
 * error was recorded (the caller may stop reading the body; later chunks are
 * ignored either way). maxChunk: the largest chunk the transport can
 * deliver (the chunk buffer size). */
bool web_tag_upload_chunk(web_tag_upload_t* u, uint64_t index, const uint8_t* data, size_t len,
                          bool final, size_t maxChunk);

/* Ends the request: commits or discards a begun upload (exactly once) and
 * returns the status to report; *result (required) describes it, *op
 * (required) says which call it came from (for web_config_api_reply).
 * transportOk false: receiving the body failed (closed, timed out, socket
 * error).
 *   - begun, write failed            -> commit (reports the sticky error)
 *   - begun, one complete file, ok   -> commit (its return code)
 *   - begun, anything else           -> discard, SYS_ERR_INVALID_PARAM with
 *                                       MSG_MULTIPLE or MSG_INCOMPLETE
 *   - begin refused                  -> its status (SYS_ERR_FAIL gets
 *                                       MSG_BEGIN_FAILED), op UPLOAD_BEGIN
 *   - nothing begun, no error        -> SYS_ERR_INVALID_PARAM, MSG_NO_FILE
 *                                       (MSG_INCOMPLETE if !transportOk)
 * Returns SYS_ERR_INVALID_PARAM without touching the upload if u, result or
 * op is NULL. */
sys_status_t web_tag_upload_finish(web_tag_upload_t* u, bool transportOk, config_status_t* result,
                                   web_config_op_t* op);

#endif
