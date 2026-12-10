#include "web_server.h"
#include <PsychicHttp.h>
#include <LittleFS.h>
#include <ArduinoJson.h>
#include "logger.h"
#include "wifi_service.h"
#include "mqtt_service.h"
#include "esp_timer.h"
#include "tag_registry.h"
#include "publisher.h"
#include "system_service.h"
#include "config_service.h"
#include "system_boot.h"
#include "system_health.h"
#include "system_monitor.h"
#include "web_status.h"
#include "web_portal.h"
#include "web_auth.h"
#include "web_config_api.h"
#include "web_tag_upload.h"
#include "web_recv.h"
#include "web_body.h"

#define MODULE "WEB_SERVER"

// Delay between a reply that announces a reboot and the restart, so the
// reply reaches the client. Runs on a one-shot esp_timer, never in a handler.
#define WEB_REBOOT_DELAY_MS 1500u

// /api/upload-tags: the file is the raw body, so the request limit is the
// file limit (config_tags_upload_write enforces it again while writing).
#define WEB_TAG_UPLOAD_MAX_REQUEST CONFIG_TAGS_MAX_BYTES

// /api/upload-tags: chunk buffer (heap, PSRAM) between the socket and the
// temp file; 8 KB keeps the number of flash writes low.
#define WEB_TAG_UPLOAD_CHUNK_BYTES 8192u

// Scratch buffer (httpd task stack, 8 KB) for reading a body that is dropped.
#define WEB_DRAIN_SCRATCH_BYTES 128u

// POST /api/config: the body was received completely, but strlen() of it
// differs from Content-Length (a NUL byte in it).
#define WEB_CONFIG_MSG_BODY_INCOMPLETE "system_config.json: request body incomplete or contains NUL"

// /api/system: budget for the fields built here (10 keys: numbers at their
// widest, a float, fwVersion), the braces and the comma before the
// web_status members: about 245 bytes with a 9-char fwVersion, so a version
// string up to about 140 chars still fits. Plus the worst cases of the
// web_status members (the Wi-Fi members, "config"/"boot", and
// "health"/"watchdog"/"logDropped", all checked by test_web_status).
// The Wi-Fi members were counted here before ISS-044 (512 then): the total
// is unchanged.
#define SYSTEM_JSON_BASE_MAX_LEN 384
#define SYSTEM_JSON_MAX_LEN                                                    \
  (SYSTEM_JSON_BASE_MAX_LEN + WEB_STATUS_WIFI_JSON_MAX_LEN + WEB_STATUS_JSON_MAX_LEN + \
   WEB_STATUS_HEALTH_JSON_MAX_LEN)

// Response buffers and the save result below are static (not on the httpd
// task stack) and shared by the handlers. That is only safe because httpd
// runs every handler on its single task, one request at a time.
#ifdef ENABLE_ASYNC
#error "web_server.cpp: static response buffers and save state assume one httpd task; PsychicHttp ENABLE_ASYNC runs handlers concurrently (add locking first)"
#endif

// Serialized reply of GET /api/system and GET /api/config (one buffer: the
// single httpd task sends each reply before it handles the next request).
#define GET_JSON_BUF_LEN \
  ((SYSTEM_JSON_MAX_LEN) > (WEB_CONFIG_GET_JSON_MAX_LEN + 1) ? (SYSTEM_JSON_MAX_LEN) \
                                                             : (WEB_CONFIG_GET_JSON_MAX_LEN + 1))
static char gGetJson[GET_JSON_BUF_LEN];
// Serialized reply of POST /api/config, /api/upload-tags,
// /api/system/normal-boot.
static char gApiJson[WEB_CONFIG_API_JSON_MAX_LEN + 1];
static_assert(sizeof(gApiJson) >= WEB_STATUS_NORMAL_BOOT_JSON_MAX_LEN,
              "normal-boot replies are written to gApiJson");
// Outcome of the last config save / tag upload (~530 bytes).
static config_status_t gSaveResult;

static PsychicHttpServer server;
static bool gServerRunning = false;
static portal_config_t gConfig;
static esp_timer_handle_t gRebootTimer = NULL;

// Basic auth that closes the connection after a 401 when the request has a
// body (ISS-034). PsychicHttp 3.1.2's AuthenticationMiddleware::run sends the
// 401 and returns ESP_OK, so httpd would drain the unread body 32 bytes per
// recv() with no overall limit: an unauthenticated client announcing a large
// Content-Length and trickling bytes would hold the httpd task. The 401 reply
// itself is the library's, unchanged.
class ClosingAuthMiddleware : public AuthenticationMiddleware {
 public:
  esp_err_t run(PsychicRequest* request, PsychicResponse* response,
                PsychicMiddlewareNext next) override {
    if (isAllowed(request)) return next();
    esp_err_t sent = AuthenticationMiddleware::run(request, response, next);  // the 401
    return web_body_close_after_reply(request->contentLength(), 0) ? ESP_FAIL : sent;
  }
};

static ClosingAuthMiddleware basicAuth;

// ------------------------------------------------------------------ reboot

// Cause and detail of the scheduled restart (restart note, ISS-005). Written
// by the httpd task only while no reboot is pending, right before the timer
// is armed; read by the timer callback on the esp_timer task.
static volatile system_restart_cause_t gRebootCause = SYSTEM_RESTART_PLANNED;
static const char* volatile gRebootDetail = "web";  // string literal

// Every restart goes through system_restart() (the note tells the next boot
// it was planned, not a crash). Allowed from the esp_timer task; never returns.
static void reboot_timer_cb(void* arg) {
  (void)arg;
  system_restart(gRebootCause, gRebootDetail);
}

static sys_status_t reboot_timer_create(void) {
  if (gRebootTimer != NULL) return SYS_OK;
  esp_timer_create_args_t args = {};
  args.callback = reboot_timer_cb;
  args.arg = NULL;
  args.dispatch_method = ESP_TIMER_TASK;
  args.name = "web_reboot";
  esp_err_t err = esp_timer_create(&args, &gRebootTimer);
  if (err != ESP_OK) {
    gRebootTimer = NULL;
    LOG_ERROR(MODULE, "Reboot timer not created (%s)", esp_err_to_name(err));
    return SYS_ERR_NO_MEMORY;
  }
  return SYS_OK;
}

// Set (never cleared) by the httpd task once the reboot timer is armed. The
// timer alone is not enough: esp_timer removes a one-shot timer from its list
// (esp_timer_is_active() false) before it calls the callback, and the callback
// (system_restart: RTC WDT, log flush, esp_restart shutdown handlers) runs for
// a while on the esp_timer task while httpd keeps serving on the other core.
// Written and read only by the httpd task (single handler task, see above).
static volatile bool gRebootArmed = false;

// True from the moment a reboot is scheduled until the device restarts,
// including while the restart itself is running. Only httpd handlers arm the
// timer, so this cannot turn true during another handler; it never turns
// false again.
static bool reboot_pending(void) {
  return gRebootArmed || (gRebootTimer != NULL && esp_timer_is_active(gRebootTimer));
}

// Restarts the device delayMs from now, from the esp_timer task, through
// system_restart(cause, detail) (detail: a string literal, at most
// SYSTEM_HEALTH_DETAIL_LEN - 1 chars are kept). Never blocks. If a reboot is
// already scheduled, that one stands with its own cause (SYS_OK).
static sys_status_t web_schedule_reboot(uint32_t delayMs, system_restart_cause_t cause,
                                        const char* detail) {
  if (reboot_timer_create() != SYS_OK) return SYS_ERR_NO_MEMORY;
  if (reboot_pending()) return SYS_OK;  // already armed: keep its cause
  gRebootCause = cause;
  gRebootDetail = detail;
  esp_err_t err = esp_timer_start_once(gRebootTimer, (uint64_t)delayMs * 1000ULL);
  if (err == ESP_ERR_INVALID_STATE) {  // already armed
    gRebootArmed = true;
    return SYS_OK;
  }
  if (err != ESP_OK) {
    LOG_ERROR(MODULE, "Reboot not scheduled (%s)", esp_err_to_name(err));
    return SYS_ERR_FAIL;
  }
  gRebootArmed = true;  // sticky: the restart may already be running (reboot_pending)
  LOG_INFO(MODULE, "Rebooting in %lu ms (%s: %s)", (unsigned long)delayMs,
           system_restart_cause_name(cause), detail);
  return SYS_OK;
}

// ----------------------------------------------------------------- replies

static esp_err_t send_json(PsychicResponse* response, int code, const char* body,
                           uint32_t retryAfterS) {
  response->setCode(code);
  response->setContentType("application/json");
  if (retryAfterS > 0) {
    char value[12];
    snprintf(value, sizeof(value), "%lu", (unsigned long)retryAfterS);
    response->addHeader("Retry-After", value);  // copied by addHeader
  }
  response->setContent(body);  // not copied: body must outlive send()
  return response->send();
}

// Sends the reply for a save outcome (see web_config_api.h).
static esp_err_t send_save_reply(PsychicResponse* response, web_config_op_t op, sys_status_t rc,
                                 const config_status_t* result, bool rebooting) {
  uint32_t retryAfterS = 0;
  int code = web_config_api_reply(op, rc, result, rebooting, gApiJson, sizeof(gApiJson),
                                  &retryAfterS);
  return send_json(response, code, gApiJson, retryAfterS);
}

// While a reboot is pending, replies 503 "Device is rebooting" and returns
// true (*sent: the send result); nothing may be saved then. Otherwise false.
static bool refused_while_rebooting(PsychicResponse* response, const char* what, esp_err_t* sent) {
  int code = web_config_api_reboot_gate(reboot_pending(), gApiJson, sizeof(gApiJson));
  if (code == 0) return false;
  LOG_WARN(MODULE, "%s refused: reboot pending", what);
  *sent = send_json(response, code, gApiJson, 0);
  return true;
}

// Schedules the reboot that applies a successful save (a planned restart,
// detail: what was saved). false: not scheduled (the reply then tells the
// user to reboot).
static bool reboot_after_save(sys_status_t rc, const char* detail) {
  return rc == SYS_OK &&
         web_schedule_reboot(WEB_REBOOT_DELAY_MS, SYSTEM_RESTART_PLANNED, detail) == SYS_OK;
}

// ------------------------------------------------------- request bodies
//
// ISS-034: no route lets PsychicHttp 3.1.2 read a body. Its loops
// (PsychicRequest::loadBody, called by PsychicWebHandler for every route
// registered with a callback, PsychicUploadHandler, MultipartProcessor)
// retry a recv() timeout forever and spin when the peer closed, holding the
// single httpd task until a reboot. Every route here is a handler of our
// own (BodyRouteHandler, TagUploadHandler, also the not-found handler) that
// reads the body through the bounded loop in web_recv: peer close ends at
// once, WEB_RECV_MAX_CONSECUTIVE_TIMEOUTS x WEB_RECV_SOCKET_TIMEOUT_S of
// silence or WEB_RECV_BODY_DEADLINE_MS overall end the request.
//
// Middleware (basic auth) is attached per route with addMiddleware(): the
// endpoint hands it to the handler, and PsychicHandler::process() runs the
// chain before handleRequest(), so the body is only read for an
// authenticated request (as before).
//
// After a handler returns ESP_OK, httpd itself reads and drops any unread
// body (httpd_req_delete, ESP-IDF 4.4: 32-byte recv() calls until the body
// is consumed, stopping at the first 0 / timeout / error, so one stall ends
// it but a slow trickle does not). Our handlers therefore never leave a body
// unread on ESP_OK: they read it (bounded), or reply and return ESP_FAIL,
// which closes the connection and skips that drain.

static int httpd_recv_adapter(void* ctx, char* buf, size_t len) {
  int n = httpd_req_recv((httpd_req_t*)ctx, buf, len);
  if (n == HTTPD_SOCK_ERR_TIMEOUT) return WEB_RECV_IO_TIMEOUT;
  if (n < 0) return WEB_RECV_IO_FAIL;
  return n;
}

static uint32_t recv_clock_ms(void* ctx) {
  (void)ctx;
  return (uint32_t)(esp_timer_get_time() / 1000);
}

// Starts the receive budget of one request.
static void recv_begin(web_recv_t* r, PsychicRequest* request) {
  web_recv_init(r, httpd_recv_adapter, request->request(), recv_clock_ms, NULL,
                WEB_RECV_BODY_DEADLINE_MS, WEB_RECV_MAX_CONSECUTIVE_TIMEOUTS);
}

// Ends a request whose body could not be received: logs, replies if the
// client is still there (408 / 400 JSON), closes the connection.
static esp_err_t body_failed(PsychicResponse* response, const char* what, web_recv_result_t res,
                             size_t got, size_t total) {
  LOG_WARN(MODULE, "%s: request body not received (%s after %lu of %lu bytes)", what,
           web_recv_result_name(res), (unsigned long)got, (unsigned long)total);
  int code = 0;
  (void)web_body_recv_done(res, gApiJson, sizeof(gApiJson), &code);  // false: res is not OK
  if (code != 0) send_json(response, code, gApiJson, 0);
  return ESP_FAIL;  // the rest of the body is unread (or the peer is gone)
}

// Return value of a handler that replied after reading `got` of `total`
// body bytes: close (ESP_FAIL) if any are unread, so httpd does not drain
// them; otherwise the send result.
static esp_err_t finish_reply(esp_err_t sent, size_t total, size_t got) {
  return web_body_close_after_reply(total, got) ? ESP_FAIL : sent;
}

// Refuses a body larger than maxBytes: 413 JSON, then closes the connection
// instead of reading it.
static esp_err_t body_too_large(PsychicResponse* response, const char* what, size_t len,
                                uint32_t maxBytes) {
  LOG_WARN(MODULE, "%s refused: body of %lu bytes", what, (unsigned long)len);
  int code = web_config_api_too_large(maxBytes, gApiJson, sizeof(gApiJson));
  send_json(response, code, gApiJson, 0);
  return ESP_FAIL;
}

// Reads and drops the whole body (bounded), then sends the reply. Used for
// replies that do not need the body (503 rebooting / no memory, 415
// multipart), so the client is still reading when the reply comes. The
// caller has checked that the body is within the route's limit.
static esp_err_t reply_after_drain(PsychicRequest* request, PsychicResponse* response,
                                   const char* what, int code, const char* body,
                                   uint32_t retryAfterS) {
  size_t total = request->contentLength();
  uint8_t scratch[WEB_DRAIN_SCRATCH_BYTES];
  web_recv_t r;
  recv_begin(&r, request);
  size_t got = 0;
  web_recv_result_t res = web_recv_body(&r, total, scratch, sizeof(scratch), NULL, NULL, &got);
  if (!web_body_recv_done(res, NULL, 0, NULL)) return body_failed(response, what, res, got, total);
  return finish_reply(send_json(response, code, body, retryAfterS), total, got);
}

// Route callback (modes: web_body.h): body is NULL (len 0) unless the mode is WEB_BODY_KEEP;
// then it is the complete body, NUL-terminated at body[len].
typedef esp_err_t (*web_body_route_fn_t)(PsychicRequest* request, PsychicResponse* response,
                                         const char* body, size_t len);

class BodyRouteHandler : public PsychicHandler {
 public:
  BodyRouteHandler(web_body_mode_t mode, size_t maxBytes, const char* what,
                   web_body_route_fn_t fn)
      : _mode(mode), _maxBytes(maxBytes), _what(what), _fn(fn) {}

  esp_err_t handleRequest(PsychicRequest* request, PsychicResponse* response) override {
    size_t len = request->contentLength();
    switch (web_body_plan(_mode, len, _maxBytes)) {
      case WEB_BODY_ACT_REPLY_NO_READ:
        return finish_reply(_fn(request, response, NULL, 0), len, 0);
      case WEB_BODY_ACT_TOO_LARGE:
        return body_too_large(response, _what, len,
                              (uint32_t)(_mode == WEB_BODY_KEEP ? _maxBytes : WEB_BODY_IGNORED_MAX));
      case WEB_BODY_ACT_READ:
        break;
    }

    web_recv_t r;
    size_t got = 0;
    if (_mode == WEB_BODY_IGNORE) {
      uint8_t scratch[WEB_DRAIN_SCRATCH_BYTES];
      recv_begin(&r, request);
      web_recv_result_t res = web_recv_body(&r, len, scratch, sizeof(scratch), NULL, NULL, &got);
      if (!web_body_recv_done(res, NULL, 0, NULL)) return body_failed(response, _what, res, got, len);
      return finish_reply(_fn(request, response, NULL, 0), len, got);
    }

    // WEB_BODY_KEEP. Up to 16 KB: malloc takes it from PSRAM (blocks above
    // CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL), falling back to internal RAM.
    char* body = (char*)malloc(len + 1);
    if (body == NULL) {
      LOG_ERROR(MODULE, "%s: no memory for a body of %lu bytes", _what, (unsigned long)len);
      uint32_t retryAfterS = 0;
      int code = web_config_api_reply(WEB_CONFIG_OP_SAVE, SYS_ERR_NO_MEMORY, NULL, false, gApiJson,
                                      sizeof(gApiJson), &retryAfterS);
      return reply_after_drain(request, response, _what, code, gApiJson, retryAfterS);
    }
    recv_begin(&r, request);
    web_recv_result_t res = web_recv_body(&r, len, (uint8_t*)body, len + 1, NULL, NULL, &got);
    if (!web_body_recv_done(res, NULL, 0, NULL)) {
      free(body);
      return body_failed(response, _what, res, got, len);
    }
    body[len] = '\0';
    esp_err_t sent = _fn(request, response, body, len);
    free(body);
    return finish_reply(sent, len, got);
  }

 private:
  web_body_mode_t _mode;
  size_t _maxBytes;
  const char* _what;  // label for logs (string literal)
  web_body_route_fn_t _fn;
};

// ------------------------------------------------------------- tag upload
//
// The file is the raw request body (the portal sends it as
// application/json). multipart/form-data is answered 415 without reading the
// body (ISS-034: PsychicHttp's multipart parser cannot end on a closed or
// stalled connection). Every request that begins an upload ends in exactly
// one commit or discard (web_tag_upload_finish), so the config upload lock
// is released at once, also when the client disappears.

static const web_tag_upload_ops_t kTagUploadOps = {
    config_begin_tags_upload, config_tags_upload_write, config_commit_tags_upload,
    config_discard_tags_upload};

// One instance; its upload state lives from the first chunk to the reply of
// one request. Safe only with one httpd task (see the check below).
#ifdef ENABLE_ASYNC
#error "TagUploadHandler keeps per-request upload state in the handler object; PsychicHttp ENABLE_ASYNC runs requests concurrently"
#endif

class TagUploadHandler : public PsychicHandler {
 public:
  TagUploadHandler() { memset(&_upload, 0, sizeof(_upload)); }

  esp_err_t handleRequest(PsychicRequest* request, PsychicResponse* response) override {
    size_t contentLen = request->contentLength();
    web_body_action_t act = web_body_plan(WEB_BODY_KEEP, contentLen, WEB_TAG_UPLOAD_MAX_REQUEST);
    if (web_tag_upload_is_multipart(request->header("Content-Type").c_str())) {
      LOG_WARN(MODULE, "Tag upload refused: multipart/form-data");
      int code = web_tag_upload_multipart_reply(gApiJson, sizeof(gApiJson));
      if (act == WEB_BODY_ACT_READ) {
        // Within the limit: drain (bounded) so curl reads the 415 and its hint.
        return reply_after_drain(request, response, "Tag upload", code, gApiJson, 0);
      }
      return finish_reply(send_json(response, code, gApiJson, 0), contentLen, 0);  // closes
    }
    if (act == WEB_BODY_ACT_TOO_LARGE) {
      return body_too_large(response, "Tag upload", contentLen, CONFIG_TAGS_MAX_BYTES);
    }
    int code = web_config_api_reboot_gate(reboot_pending(), gApiJson, sizeof(gApiJson));
    if (code != 0) {
      LOG_WARN(MODULE, "Tag upload refused: reboot pending");
      return reply_after_drain(request, response, "Tag upload", code, gApiJson, 0);
    }

    // Up to 8 KB: malloc takes it from PSRAM, falling back to internal RAM.
    uint8_t* chunk = (uint8_t*)malloc(WEB_TAG_UPLOAD_CHUNK_BYTES);
    if (chunk == NULL) {
      LOG_ERROR(MODULE, "Tag upload: no memory for the receive buffer");
      uint32_t retryAfterS = 0;
      code = web_config_api_reply(WEB_CONFIG_OP_UPLOAD_BEGIN, SYS_ERR_NO_MEMORY, NULL, false,
                                  gApiJson, sizeof(gApiJson), &retryAfterS);
      return reply_after_drain(request, response, "Tag upload", code, gApiJson, retryAfterS);
    }

    web_tag_upload_reset(&_upload, &kTagUploadOps);
    web_recv_t r;
    recv_begin(&r, request);
    size_t got = 0;
    web_recv_result_t res =
        web_tag_upload_receive(&_upload, &r, contentLen, chunk, WEB_TAG_UPLOAD_CHUNK_BYTES, &got);
    free(chunk);

    bool transportOk = web_body_recv_done(res, NULL, 0, NULL);
    web_config_op_t op = WEB_CONFIG_OP_UPLOAD;
    sys_status_t rc = web_tag_upload_finish(&_upload, transportOk, &gSaveResult, &op);
    if (!transportOk) {
      // Discarded (or, after a failed write, committed to report the error:
      // nothing is saved either way). The lock is released.
      return body_failed(response, "Tag upload", res, got, contentLen);
    }
    if (rc != SYS_OK && _upload.ended != WEB_TAG_UPLOAD_END_COMMIT) {
      // Refused before a commit (a commit's outcome is logged by config_service).
      LOG_WARN(MODULE, "Tag upload not saved (%s): %s", web_status_error_name(rc),
               gSaveResult.faultCount > 0 ? gSaveResult.faults[0] : "-");
    }
    bool rebooting = reboot_after_save(rc, "web tags");
    return finish_reply(send_save_reply(response, op, rc, &gSaveResult, rebooting), contentLen,
                        got);
  }

 private:
  web_tag_upload_t _upload;
};

// ------------------------------------------------------------------- init

sys_status_t web_server_init(const portal_config_t* cfg) {
  // NULL or empty credentials do not fail init (recovery boot step, ADR
  // 0007): web_auth_select substitutes the recovery login below.
  if (cfg == NULL) {
    LOG_ERROR(MODULE, "Invalid portal config");
    return SYS_ERR_INVALID_PARAM;
  }
  LOG_INFO(MODULE, "Initializing...");
  memcpy(&gConfig, cfg, sizeof(portal_config_t));

  // Created once here; web_schedule_reboot retries if this failed.
  (void)reboot_timer_create();

  // Socket receive timeout of one recv() (applied by httpd_start in
  // web_server_start). Set here, not left to the library default, because
  // the body budget in web_recv.h is counted in these timeouts.
  server.config.recv_wait_timeout = WEB_RECV_SOCKET_TIMEOUT_S;

  // Not used by our handlers (each route has its own limit, see
  // BodyRouteHandler); kept as the limit of any library handler.
  server.maxRequestBodySize = CONFIG_SYSTEM_MAX_BYTES;

  // Configure the Basic Auth Middleware once at startup. PsychicHttp skips
  // authentication if either credential is "" (ISS-030): never hand it one.
  // Not an init failure: this is a recovery boot step (ADR 0007), so the
  // portal stays up behind the recovery login instead.
  const char* authUser = NULL;
  const char* authPass = NULL;
  if (web_auth_select(gConfig.username, gConfig.password, &authUser, &authPass)) {
    LOG_ERROR(MODULE, "Missing or empty portal username or password: using the recovery login");
  }
  basicAuth.setUsername(authUser);  // copied by the middleware (std::string)
  basicAuth.setPassword(authPass);
  basicAuth.setRealm("Secure Setup Portal");
  basicAuth.setAuthMethod(BASIC_AUTH);

  // 1. GET /: the portal page built into the firmware (gzip, ADR 0006).
  // Never read from LittleFS, so a formatted filesystem keeps the UI.
  const web_portal_asset_t* portal = web_portal_asset();
  if (web_portal_gzip_valid(portal->gz, portal->gzLen, portal->htmlLen)) {
    LOG_INFO(MODULE, "Portal built in: %lu bytes (gzip %lu), sha256 %s",
             (unsigned long)portal->htmlLen, (unsigned long)portal->gzLen, portal->htmlSha256);
  } else {
    LOG_ERROR(MODULE, "Built-in portal page is invalid: GET / will answer 500");
  }
  //
  // Every route is a BodyRouteHandler or TagUploadHandler (bounded body
  // reads, ISS-034), never server.on(uri, method, callback), which would
  // create a PsychicWebHandler that reads the body with loadBody().
  server.on("/", HTTP_GET, new BodyRouteHandler(WEB_BODY_IGNORE, 0, "GET /",
      [](PsychicRequest *request, PsychicResponse *response, const char *body,
         size_t len) -> esp_err_t {
    (void)request;
    (void)body;
    (void)len;
    web_portal_reply_t reply;
    web_portal_reply(web_portal_asset(), &reply);
    response->setCode(reply.code);
    response->setContentType(reply.contentType);
    if (reply.contentEncoding != NULL) {
      response->addHeader("Content-Encoding", reply.contentEncoding);
    }
    response->addHeader("Cache-Control", reply.cacheControl);
    response->setContent(reply.body, reply.bodyLen);  // static storage: not copied
    return response->send();
  }))->addMiddleware(&basicAuth);

  // 2. GET API: the running system configuration (what the device uses,
  // including defaults that replaced bad fields), in the system_config.json
  // schema. Never read from LittleFS: after a format there is no file
  // (ISS-029). Passwords are included as before; masking them is ISS-017.
  server.on("/api/config", HTTP_GET, new BodyRouteHandler(WEB_BODY_IGNORE, 0, "GET /api/config",
      [](PsychicRequest *request, PsychicResponse *response, const char *body,
         size_t len) -> esp_err_t {
    (void)request;
    (void)body;
    (void)len;
    uint32_t retryAfterS = 0;
    sys_status_t rc = SYS_OK;
    int code = web_config_api_get_reply(config_get_system(), NULL, gGetJson, sizeof(gGetJson),
                                        &retryAfterS, &rc);
    if (rc != SYS_OK) {
      LOG_WARN(MODULE, "GET /api/config: %d (%s)", code, web_status_error_name(rc));
    }
    return send_json(response, code, gGetJson, retryAfterS);
  }))->addMiddleware(&basicAuth);

  // 3. POST API: save the system configuration. The raw body goes to
  // config_save_system (validated, atomic, with backup); reboot only after a
  // successful save, from a timer. 503 while a reboot is pending. A body
  // over CONFIG_SYSTEM_MAX_BYTES gets 413 JSON before it is read; 503 JSON
  // if its buffer cannot be allocated (BodyRouteHandler).
  server.on("/api/config", HTTP_POST,
            new BodyRouteHandler(WEB_BODY_KEEP, CONFIG_SYSTEM_MAX_BYTES, "Config save",
      [](PsychicRequest *request, PsychicResponse *response, const char *body,
         size_t len) -> esp_err_t {
    (void)request;
    esp_err_t sent = ESP_OK;
    if (refused_while_rebooting(response, "Config save", &sent)) return sent;  // body was read
    if (strlen(body) != len) {
      web_config_api_set_fault(&gSaveResult, WEB_CONFIG_MSG_BODY_INCOMPLETE);
      LOG_WARN(MODULE, "Config save refused: %s", WEB_CONFIG_MSG_BODY_INCOMPLETE);
      return send_save_reply(response, WEB_CONFIG_OP_SAVE, SYS_ERR_INVALID_PARAM, &gSaveResult,
                             false);
    }
    sys_status_t rc = config_save_system(body, len, &gSaveResult);  // logs the outcome
    bool rebooting = reboot_after_save(rc, "web config");
    return send_save_reply(response, WEB_CONFIG_OP_SAVE, rc, &gSaveResult, rebooting);
  }))->addMiddleware(&basicAuth);

  // 4. POST API: upload tag_config.json (the raw body, as the portal sends
  // it; multipart/form-data gets 415), streamed into the config service's
  // temp file and committed only when complete. 503 while a reboot is
  // pending.
  server.on("/api/upload-tags", HTTP_POST, new TagUploadHandler())->addMiddleware(&basicAuth);

  // 5. POST API: Reboot (503 if one is already pending)
  server.on("/api/reboot", HTTP_POST, new BodyRouteHandler(WEB_BODY_IGNORE, 0, "Reboot",
      [](PsychicRequest *request, PsychicResponse *response, const char *body,
         size_t len) -> esp_err_t {
    (void)request;
    (void)body;
    (void)len;
    esp_err_t sent = ESP_OK;
    if (refused_while_rebooting(response, "Reboot", &sent)) return sent;
    if (web_schedule_reboot(WEB_REBOOT_DELAY_MS, SYSTEM_RESTART_PLANNED, "web reboot") != SYS_OK) {
      return send_json(response, 500,
                       "{\"status\":\"error\",\"message\":\"Reboot could not be scheduled\"}", 0);
    }
    return send_json(response, 200, "{\"status\":\"ok\",\"message\":\"Rebooting...\"}", 0);
  }))->addMiddleware(&basicAuth);

  // 6. GET API: System Health Dashboard
  server.on("/api/system", HTTP_GET, new BodyRouteHandler(WEB_BODY_IGNORE, 0, "GET /api/system",
      [](PsychicRequest *request, PsychicResponse *response, const char *body,
         size_t len) -> esp_err_t {
    (void)request;
    (void)body;
    (void)len;
    JsonDocument doc;
    JsonObject root = doc.to<JsonObject>();
    // ── System Overview ──
    doc["uptime"] = esp_timer_get_time() / 1000000;
    doc["freeHeap"] = ESP.getFreeHeap();
    doc["minFreeHeap"] = ESP.getMinFreeHeap();
    doc["cpuTemp"] = temperatureRead();
    doc["fwVersion"] = GATEWAY_VERSION;
    // ── Flash Storage ──
    doc["flashTotal"] = LittleFS.totalBytes();
    doc["flashUsed"] = LittleFS.usedBytes();
    // ── Wi-Fi (ISS-044): connected = the state machine's GOT_IP, not
    // WiFi.isConnected() (stays true after an AUTH_EXPIRE disconnect in
    // Arduino-ESP32 2.0.17). IP and RSSI are read only in the states that show
    // them (web_status_add_wifi). ──
    web_wifi_status_t wifi = {};
    wifi.state = wifi_get_connection_state();
    wifi.stationDisabled = wifi_station_disabled();
    if (wifi.state == WIFI_CONNECTION_STATE_GOT_IP) {
      IPAddress ip = WiFi.localIP();
      for (int i = 0; i < 4; i++) wifi.ip[i] = ip[i];
    }
    if (wifi.state == WIFI_CONNECTION_STATE_GOT_IP ||
        wifi.state == WIFI_CONNECTION_STATE_CONNECTED) {
      wifi.rssi = WiFi.RSSI();
    }
    web_status_add_wifi(root, &wifi);
    // ── MQTT ──
    doc["mqttStatus"] = (mqtt_get_connection_state() == MQTT_CONN_CONNECTED);
    // ── Fieldbus ──
    doc["activeTags"] = tag_count();
    doc["publisherStatus"] = (publisher_get_state() == PUBLISHER_STATE_RUNNING);
    // ── Config load and boot faults (ISS-001) ──
    web_status_add_config(root, config_get_status());
    bool bootComplete = system_boot_is_complete();  // read before the status
    web_status_add_boot(root, system_get_boot_status(), bootComplete);
    // ── Reset reason, boot counters, safe mode, watchdogs (ISS-005) ──
    system_health_snapshot_t health;  // < 256 B (static_assert in system_health.cpp)
    system_health_get(&health);
    web_status_add_health(root, &health, (uint64_t)(esp_timer_get_time() / 1000));
    system_monitor_status_t monitor;
    system_monitor_get_status(&monitor);
    web_status_add_watchdog(root, &monitor, logger_dropped_count());

    size_t jsonLen = measureJson(doc);
    if (doc.overflowed() || jsonLen >= sizeof(gGetJson) ||
        serializeJson(doc, gGetJson, sizeof(gGetJson)) != jsonLen) {
      LOG_ERROR(MODULE, "/api/system response too large (%lu bytes)", (unsigned long)jsonLen);
      response->setCode(500);
      response->setContentType("application/json");
      response->setContent("{\"status\":\"error\",\"message\":\"System status too large\"}");
      return response->send();
    }
    response->setCode(200);
    response->setContentType("application/json");
    response->setContent(gGetJson);
    return response->send();
  }))->addMiddleware(&basicAuth);

  // 7. POST API: leave safe mode for one normal attempt (ISS-005). No body
  // (a small stray one is read and dropped). Only in safe mode: 409
  // otherwise; 503 while a reboot is pending; 202 once the reboot timer is
  // armed with cause USER_NORMAL_BOOT (decision: web_status_normal_boot_*).
  server.on("/api/system/normal-boot", HTTP_POST,
            new BodyRouteHandler(WEB_BODY_IGNORE, 0, "Normal boot",
      [](PsychicRequest *request, PsychicResponse *response, const char *body,
         size_t len) -> esp_err_t {
    (void)request;
    (void)body;
    (void)len;
    int code = web_status_normal_boot_gate(reboot_pending(), system_health_safe_mode(), gApiJson,
                                           sizeof(gApiJson));
    if (code != 0) {
      LOG_WARN(MODULE, "Normal boot refused: %s",
               code == 503 ? "reboot pending" : "not in safe mode");
      return send_json(response, code, gApiJson, 0);
    }
    bool scheduled = web_schedule_reboot(WEB_REBOOT_DELAY_MS, SYSTEM_RESTART_USER_NORMAL_BOOT,
                                         "web normal boot") == SYS_OK;
    if (scheduled) LOG_WARN(MODULE, "Safe mode: normal boot requested from the portal");
    code = web_status_normal_boot_reply(scheduled, gApiJson, sizeof(gApiJson));
    return send_json(response, code, gApiJson, 0);
  }))->addMiddleware(&basicAuth);

  // 8. Captive Portal Redirect rule: every unmatched path or method (no
  // authentication). Not server.onNotFound(), which installs a
  // PsychicWebHandler (loadBody). The body is never read: a request with one
  // gets the redirect and the connection is closed.
  server.defaultEndpoint->setHandler(new BodyRouteHandler(WEB_BODY_REFUSE, 0, "Not found",
      [](PsychicRequest *request, PsychicResponse *response, const char *body,
         size_t len) -> esp_err_t {
    (void)request;
    (void)body;
    (void)len;
    response->setCode(302);
    response->addHeader("Location", "http://192.168.4.1/");
    return response->send();
  }));

  return SYS_OK;
}

sys_status_t web_server_start(void) {
  if (gServerRunning) return SYS_OK;

  if(server.begin() != ESP_OK){
    LOG_ERROR(MODULE, "Failed to start the server");
    return SYS_ERR_FAIL;
  }

  gServerRunning = true;
  LOG_INFO(MODULE, "Sever running on Port 80");
  return SYS_OK;
}

sys_status_t web_server_stop(void) {
  if (!gServerRunning) return SYS_OK;

  LOG_INFO(MODULE, "Stopping Web Server...");

  if(server.end() != ESP_OK){
    LOG_ERROR(MODULE, "Failed to stop the server");
    return SYS_ERR_FAIL;
  }

  gServerRunning = false;
  LOG_INFO(MODULE, "Stopped the server");
  return SYS_OK;
}
