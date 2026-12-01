#ifndef WEB_CONFIG_API_H
#define WEB_CONFIG_API_H

/**
 * @file web_config_api.h
 * @brief Host-testable HTTP replies for configuration saves (ISS-002):
 *        POST /api/config and POST /api/upload-tags.
 *
 * No Arduino / PsychicHttp / LittleFS dependencies: web_server.cpp calls
 * config_save_system() / the tag upload functions and passes their result in.
 *
 * Reply per sys_status_t (body is always a JSON object with "status" and
 * "message"):
 *   SYS_OK                 200 "ok"    "Saved. Rebooting..." (rebooting) or
 *                                      "Saved. Reboot the device to apply.",
 *                                      "rebooting": true|false (only here)
 *   SYS_ERR_INVALID_PARAM  400 "error" "Configuration rejected",
 *                                      "faults": [...], "faultTotal": n
 *   SYS_ERR_NO_MEMORY      503 "error" "Not enough memory, try again"
 *                                      (*retryAfterS = WEB_CONFIG_API_RETRY_AFTER_S)
 *   SYS_ERR_BUSY           409 "error" "Another save is in progress"
 *   SYS_ERR_FAIL           500 "error" "Saving failed", "faults": [...]
 *   SYS_ERR_INVALID_STATE  op SAVE / UPLOAD_BEGIN: 503 "Configuration storage
 *                          not ready" (config_init has not run; no retry hint)
 *                          op UPLOAD: 409 "Upload expired or not started"
 *   anything else          500 "error" "Saving failed", "faults": [...]
 *
 * Fault strings are copied with every byte outside printable ASCII replaced
 * by '?', bounded by CONFIG_FAULT_MSG_LEN - 1 even without a NUL, at most
 * CONFIG_MAX_FAULTS of them (faultCount clamped). They never contain
 * configuration values (config_service guarantees that).
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "config_parse.h"
#include "system_err.h"

/* Which call produced the status: decides what SYS_ERR_INVALID_STATE means. */
typedef enum {
  WEB_CONFIG_OP_SAVE = 0,      /* config_save_system */
  WEB_CONFIG_OP_UPLOAD_BEGIN,  /* config_begin_tags_upload (no upload yet) */
  WEB_CONFIG_OP_UPLOAD         /* write / commit / discard of a begun upload */
} web_config_op_t;

/* Retry-After (seconds) sent with SYS_ERR_NO_MEMORY. */
#define WEB_CONFIG_API_RETRY_AFTER_S 5u

/* Largest body web_config_api_reply() writes (without the NUL): 8 faults of
 * 63 chars that all need escaping, the longest message, faultTotal 65535.
 * Measured worst case is 1115 bytes; checked by test_web_config_api. */
#define WEB_CONFIG_API_JSON_MAX_LEN 1280

/* Builds the reply for `status` (result may be NULL: no faults).
 * Writes a NUL-terminated JSON body into out (outSize should be at least
 * WEB_CONFIG_API_JSON_MAX_LEN + 1; if it is smaller and the body does not
 * fit, a short body without faults is written, or "" if even that does not
 * fit). *retryAfterS (may be NULL) is set to the Retry-After value in
 * seconds, 0 for none. Returns the HTTP status code. */
int web_config_api_reply(web_config_op_t op, sys_status_t status, const config_status_t* result,
                         bool rebooting, char* out, size_t outSize, uint32_t* retryAfterS);

/* Gate for every request that saves configuration or reboots (POST
 * /api/config, /api/upload-tags before the upload begins, /api/reboot).
 * rebootPending: a reboot is already scheduled. Then nothing may be saved
 * (the save would race the restart): writes
 * {"status":"error","message":"Device is rebooting"} and returns 503 ("" if
 * it does not fit; out may be NULL). Otherwise returns 0 and leaves out
 * untouched: go ahead. */
int web_config_api_reboot_gate(bool rebootPending, char* out, size_t outSize);

/* Body for a request larger than maxBytes (HTTP 413):
 * {"status":"error","message":"Too large (max <maxBytes> bytes)"}.
 * Returns 413. */
int web_config_api_too_large(uint32_t maxBytes, char* out, size_t outSize);

/* Resets *result and records one fault message (copied as given, truncated
 * to CONFIG_FAULT_MSG_LEN - 1). For rejections decided by the web layer
 * itself (no file in the upload, upload incomplete...). No-op if result or
 * msg is NULL. */
void web_config_api_set_fault(config_status_t* result, const char* msg);

#endif
