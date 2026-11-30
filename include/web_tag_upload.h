#ifndef WEB_TAG_UPLOAD_H
#define WEB_TAG_UPLOAD_H

/**
 * @file web_tag_upload.h
 * @brief Host-testable bookkeeping of one POST /api/upload-tags request
 *        (ISS-002): turns the chunk callbacks of PsychicUploadHandler into
 *        config_begin_tags_upload / _write / _commit / _discard calls.
 *
 * No Arduino / PsychicHttp dependencies: the config calls go through a
 * web_tag_upload_ops_t table (config_service functions in the firmware,
 * fakes in host tests).
 *
 * Per request: web_tag_upload_reset() -> web_tag_upload_chunk() for every
 * callback -> web_tag_upload_finish() exactly once. Guarantees:
 *   - every successful begin ends in exactly one commit or discard;
 *   - commit only if exactly one file was received completely (in order,
 *     final chunk seen) and every write succeeded, or after a failed write
 *     (the config layer then reports the sticky error and saves nothing);
 *   - the first error stops all further config calls for the request.
 *
 * Chunk rules (PsychicHttp 3.1.2, see web_server.cpp): `index` is the offset
 * of the chunk in its file, so index 0 starts a file; a second index 0 means
 * a second file. A chunk with len 0 that is not final, a chunk larger than
 * maxChunk, or data NULL with len > 0 means the connection broke (the
 * library passes recv() results through unchecked). That only happens on
 * the raw-body path, which is also the only one where returning false stops
 * the receive loop: a peer that closes mid-multipart is never reported (the
 * library's multipart loop spins), so clients should send raw bodies.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "config_parse.h"
#include "system_err.h"
#include "web_config_api.h"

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

/* Result of the library's receive loop (esp_err_t mapped by the caller):
 * ESP_OK, ESP_ERR_HTTPD_INVALID_REQ (multipart without a boundary: no file),
 * anything else (ESP_FAIL). */
typedef enum {
  WEB_TAG_UPLOAD_RX_OK = 0,
  WEB_TAG_UPLOAD_RX_NO_BOUNDARY,
  WEB_TAG_UPLOAD_RX_FAIL
} web_tag_upload_rx_t;

/* Was the request body received without a transport failure? Call before
 * web_tag_upload_finish with recorded = u->err.
 *   RX_OK, RX_NO_BOUNDARY                       -> true
 *   RX_FAIL, raw body, recorded BEGIN / WRITE / MULTIPLE
 *                                               -> true (our callback refused
 *                                                  a chunk to stop reading)
 *   RX_FAIL, raw body, recorded NONE / STREAM   -> false (socket error, or
 *                                                  recv() returned 0 / a bad
 *                                                  length: peer closed)
 *   RX_FAIL, multipart                          -> false (multipart ignores
 *                                                  the callback's return value,
 *                                                  so only the socket fails it)
 * false: the caller closes the connection after replying. */
bool web_tag_upload_transport_ok(bool multipart, web_tag_upload_rx_t rx,
                                 web_tag_upload_err_t recorded);

/* Starts a request. If *u still holds a begun upload (finish was never
 * called), that upload is discarded first. */
void web_tag_upload_reset(web_tag_upload_t* u, const web_tag_upload_ops_t* ops);

/* One chunk from the upload callback. Returns true to keep receiving, false
 * once an error was recorded (the caller may stop reading the body; later
 * chunks are ignored either way). maxChunk: the largest chunk the transport
 * can deliver (FILE_CHUNK_SIZE). */
bool web_tag_upload_chunk(web_tag_upload_t* u, uint64_t index, const uint8_t* data, size_t len,
                          bool final, size_t maxChunk);

/* Ends the request: commits or discards a begun upload (exactly once) and
 * returns the status to report; *result (required) describes it, *op
 * (required) says which call it came from (for web_config_api_reply).
 * transportOk false: receiving the body failed (socket error).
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
