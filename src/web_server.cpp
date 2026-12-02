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
#include "web_status.h"
#include "web_portal.h"
#include "web_auth.h"
#include "web_config_api.h"
#include "web_tag_upload.h"

#define MODULE "WEB_SERVER"

// Delay between a reply that announces a reboot and the restart, so the
// reply reaches the client. Runs on a one-shot esp_timer, never in a handler.
#define WEB_REBOOT_DELAY_MS 1500u

// /api/upload-tags: largest request accepted before reading it. The file
// limit is enforced by config_tags_upload_write; the slack covers the
// multipart boundaries and part headers around the file.
#define WEB_TAG_UPLOAD_MULTIPART_SLACK 2048u
#define WEB_TAG_UPLOAD_MAX_REQUEST (CONFIG_TAGS_MAX_BYTES + WEB_TAG_UPLOAD_MULTIPART_SLACK)

// POST /api/config: the raw body went in, but strlen() of it differs from
// Content-Length (connection broke while loading it, or a NUL byte).
#define WEB_CONFIG_MSG_BODY_INCOMPLETE "system_config.json: request body incomplete or contains NUL"

// /api/system: budget for the fields other than "config"/"boot" (14 short
// keys, numbers, IP string, fwVersion), plus the worst case of those two.
#define SYSTEM_JSON_BASE_MAX_LEN 512
#define SYSTEM_JSON_MAX_LEN (SYSTEM_JSON_BASE_MAX_LEN + WEB_STATUS_JSON_MAX_LEN)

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
// Serialized reply of POST /api/config, /api/upload-tags.
static char gApiJson[WEB_CONFIG_API_JSON_MAX_LEN + 1];
// Outcome of the last config save / tag upload (~530 bytes).
static config_status_t gSaveResult;

static PsychicHttpServer server;
static bool gServerRunning = false;
static portal_config_t gConfig;
static esp_timer_handle_t gRebootTimer = NULL;

// Declare the Authentication Middleware object globally
static AuthenticationMiddleware basicAuth;

// ------------------------------------------------------------------ reboot

static void reboot_timer_cb(void* arg) {
  (void)arg;
  esp_restart();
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

// Restarts the device delayMs from now, from the esp_timer task. Never
// blocks. If a reboot is already scheduled, that one stands (SYS_OK).
static sys_status_t web_schedule_reboot(uint32_t delayMs) {
  if (reboot_timer_create() != SYS_OK) return SYS_ERR_NO_MEMORY;
  esp_err_t err = esp_timer_start_once(gRebootTimer, (uint64_t)delayMs * 1000ULL);
  if (err == ESP_ERR_INVALID_STATE) return SYS_OK;  // already armed
  if (err != ESP_OK) {
    LOG_ERROR(MODULE, "Reboot not scheduled (%s)", esp_err_to_name(err));
    return SYS_ERR_FAIL;
  }
  LOG_INFO(MODULE, "Rebooting in %lu ms", (unsigned long)delayMs);
  return SYS_OK;
}

// True once a reboot is scheduled (the timer is only armed from httpd
// handlers, so this cannot change during a handler).
static bool reboot_pending(void) {
  return gRebootTimer != NULL && esp_timer_is_active(gRebootTimer);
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

// Schedules the reboot that applies a successful save. false: not scheduled
// (the reply then tells the user to reboot).
static bool reboot_after_save(sys_status_t rc) {
  return rc == SYS_OK && web_schedule_reboot(WEB_REBOOT_DELAY_MS) == SYS_OK;
}

// ------------------------------------------------------------- tag upload
//
// PsychicHttp 3.1.2 PsychicUploadHandler, as read from its source:
//  - handleRequest() runs after the middleware (basic auth). It refuses a
//    request larger than server.maxUploadSize, then calls the upload
//    callback per chunk and, only if that returned ESP_OK, onRequest();
//    on any error it sends its own text/html 500/400 and onRequest() is
//    never called. A socket error is reported only as that ESP_FAIL.
//  - Multipart: index = offset of the chunk in its file (0 starts a file,
//    again for every file part), at most FILE_CHUNK_SIZE bytes, final =
//    true at the closing boundary (possibly with len 0). An empty file part
//    produces no callback. The callback's return value is ignored. A
//    malformed body stops the parser silently and still returns ESP_OK
//    (no final chunk).
//  - Raw body (any Content-Type that does not contain
//    "multipart/form-data", PsychicRequest::isMultipart()): index = bytes so
//    far, final when Content-Length is reached; returning ESP_FAIL from the
//    callback stops reading. recv() results other than timeout/fail (0 when
//    the peer closed, other negatives) are passed to the callback unchecked
//    as len; web_tag_upload_chunk treats them as a broken stream.
// So this handler overrides handleRequest(): every request ends in exactly
// one commit or discard (web_tag_upload_finish) and exactly one reply built
// here, whatever the library reported.
//
// Disconnects: only the raw-body path recovers (the upload is discarded and
// the config lock released at once). The library's multipart loop never
// ends when recv() returns 0 after the peer closed: httpd hangs in it. The
// portal therefore sends the file as the raw body (application/json);
// multipart is still accepted for curl -F users.

static const web_tag_upload_ops_t kTagUploadOps = {
    config_begin_tags_upload, config_tags_upload_write, config_commit_tags_upload,
    config_discard_tags_upload};

// One instance; its upload state lives from the first chunk to the reply of
// one request. Safe only with one httpd task (see the check below).
#ifdef ENABLE_ASYNC
#error "TagUploadHandler keeps per-request upload state in the handler object; PsychicHttp ENABLE_ASYNC runs requests concurrently"
#endif

class TagUploadHandler : public PsychicUploadHandler {
 public:
  TagUploadHandler() {
    memset(&_upload, 0, sizeof(_upload));
    onUpload([this](PsychicRequest* request, const String& filename, uint64_t index, uint8_t* data,
                    size_t len, bool final) -> esp_err_t {
      (void)request;
      (void)filename;
      return web_tag_upload_chunk(&_upload, index, data, len, final, FILE_CHUNK_SIZE) ? ESP_OK
                                                                                      : ESP_FAIL;
    });
  }

  esp_err_t handleRequest(PsychicRequest* request, PsychicResponse* response) override {
    esp_err_t sent = ESP_OK;
    if (refused_while_rebooting(response, "Tag upload", &sent)) {
      return sent;  // nothing begun; httpd drains the body (the restart is ~1.5 s away)
    }
    size_t contentLen = request->contentLength();
    if (contentLen > WEB_TAG_UPLOAD_MAX_REQUEST) {
      LOG_WARN(MODULE, "Tag upload refused: request of %lu bytes", (unsigned long)contentLen);
      int code = web_config_api_too_large(CONFIG_TAGS_MAX_BYTES, gApiJson, sizeof(gApiJson));
      send_json(response, code, gApiJson, 0);
      return ESP_FAIL;  // close the connection instead of reading the body
    }

    web_tag_upload_reset(&_upload, &kTagUploadOps);
    bool multipart = request->isMultipart();
    esp_err_t err = multipart ? _multipartUploadHandler(request) : _basicUploadHandler(request);

    web_tag_upload_rx_t rx = (err == ESP_OK)                      ? WEB_TAG_UPLOAD_RX_OK
                             : (err == ESP_ERR_HTTPD_INVALID_REQ) ? WEB_TAG_UPLOAD_RX_NO_BOUNDARY
                                                                  : WEB_TAG_UPLOAD_RX_FAIL;
    bool transportOk = web_tag_upload_transport_ok(multipart, rx, _upload.err);

    web_config_op_t op = WEB_CONFIG_OP_UPLOAD;
    sys_status_t rc = web_tag_upload_finish(&_upload, transportOk, &gSaveResult, &op);
    if (rc != SYS_OK && _upload.ended != WEB_TAG_UPLOAD_END_COMMIT) {
      // Refused before a commit (a commit's outcome is logged by config_service).
      LOG_WARN(MODULE, "Tag upload not saved (%s): %s", web_status_error_name(rc),
               gSaveResult.faultCount > 0 ? gSaveResult.faults[0] : "-");
    }
    bool rebooting = reboot_after_save(rc);
    sent = send_save_reply(response, op, rc, &gSaveResult, rebooting);
    // A broken transfer: close the connection. Otherwise httpd drains any
    // unread rest of the body and keeps the connection.
    return transportOk ? sent : ESP_FAIL;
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

  // Bodies loaded into memory (POST /api/config) are limited to the largest
  // system config; the upload route has its own limit.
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
  server.on("/", HTTP_GET, [](PsychicRequest *request, PsychicResponse *response) {
    (void)request;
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
  })->addMiddleware(&basicAuth);

  // 2. GET API: the running system configuration (what the device uses,
  // including defaults that replaced bad fields), in the system_config.json
  // schema. Never read from LittleFS: after a format there is no file
  // (ISS-029). Passwords are included as before; masking them is ISS-017.
  server.on("/api/config", HTTP_GET, [](PsychicRequest *request, PsychicResponse *response) {
    (void)request;
    uint32_t retryAfterS = 0;
    sys_status_t rc = SYS_OK;
    int code = web_config_api_get_reply(config_get_system(), NULL, gGetJson, sizeof(gGetJson),
                                        &retryAfterS, &rc);
    if (rc != SYS_OK) {
      LOG_WARN(MODULE, "GET /api/config: %d (%s)", code, web_status_error_name(rc));
    }
    return send_json(response, code, gGetJson, retryAfterS);
  })->addMiddleware(&basicAuth);

  // 3. POST API: save the system configuration. The raw body goes to
  // config_save_system (validated, atomic, with backup); reboot only after a
  // successful save, from a timer. 503 while a reboot is pending.
  server.on("/api/config", HTTP_POST, [](PsychicRequest *request, PsychicResponse *response) {
    esp_err_t sent = ESP_OK;
    if (refused_while_rebooting(response, "Config save", &sent)) return sent;
    const char* body = request->bodyCStr();
    size_t len = strlen(body);
    if (len != request->contentLength()) {
      web_config_api_set_fault(&gSaveResult, WEB_CONFIG_MSG_BODY_INCOMPLETE);
      LOG_WARN(MODULE, "Config save refused: %s", WEB_CONFIG_MSG_BODY_INCOMPLETE);
      return send_save_reply(response, WEB_CONFIG_OP_SAVE, SYS_ERR_INVALID_PARAM, &gSaveResult,
                             false);
    }
    sys_status_t rc = config_save_system(body, len, &gSaveResult);  // logs the outcome
    bool rebooting = reboot_after_save(rc);
    return send_save_reply(response, WEB_CONFIG_OP_SAVE, rc, &gSaveResult, rebooting);
  })->addMiddleware(&basicAuth)
    ->addMiddleware([](PsychicRequest *request, PsychicResponse *response,
                       PsychicMiddlewareNext next) -> esp_err_t {
      // Runs before the body is loaded: 413 with a JSON reply instead of the
      // library's text/html 400.
      if (request->contentLength() > CONFIG_SYSTEM_MAX_BYTES) {
        LOG_WARN(MODULE, "Config save refused: body of %lu bytes",
                 (unsigned long)request->contentLength());
        int code = web_config_api_too_large(CONFIG_SYSTEM_MAX_BYTES, gApiJson, sizeof(gApiJson));
        send_json(response, code, gApiJson, 0);
        return ESP_FAIL;  // close the connection instead of reading the body
      }
      return next();
    });

  // 4. POST API: upload tag_config.json (raw body, as the portal sends it,
  // or multipart), streamed into the config service's temp file and
  // committed only when complete. 503 while a reboot is pending.
  server.on("/api/upload-tags", HTTP_POST, new TagUploadHandler())->addMiddleware(&basicAuth);

  // 5. POST API: Reboot (503 if one is already pending)
  server.on("/api/reboot", HTTP_POST, [](PsychicRequest *request, PsychicResponse *response) {
    esp_err_t sent = ESP_OK;
    if (refused_while_rebooting(response, "Reboot", &sent)) return sent;
    if (web_schedule_reboot(WEB_REBOOT_DELAY_MS) != SYS_OK) {
      return send_json(response, 500,
                       "{\"status\":\"error\",\"message\":\"Reboot could not be scheduled\"}", 0);
    }
    return send_json(response, 200, "{\"status\":\"ok\",\"message\":\"Rebooting...\"}", 0);
  })->addMiddleware(&basicAuth);

  // 6. GET API: System Health Dashboard
  server.on("/api/system", HTTP_GET, [](PsychicRequest *request, PsychicResponse *response) {
    JsonDocument doc;
    // ── System Overview ──
    doc["uptime"] = esp_timer_get_time() / 1000000;
    doc["freeHeap"] = ESP.getFreeHeap();
    doc["minFreeHeap"] = ESP.getMinFreeHeap();
    doc["cpuTemp"] = temperatureRead();
    doc["fwVersion"] = GATEWAY_VERSION;
    // ── Flash Storage ──
    doc["flashTotal"] = LittleFS.totalBytes();
    doc["flashUsed"] = LittleFS.usedBytes();
    // ── Wi-Fi ──
    connection_state_t wifiState = wifi_get_connection_state();
    doc["wifiStatus"] = wifi_is_connected();
    doc["wifiStateCode"] = (int)wifiState;
    if (wifiState == WIFI_CONNECTION_STATE_GOT_IP) {
      doc["ipAddress"] = WiFi.localIP().toString();
      doc["rssi"] = WiFi.RSSI();
    } else if (wifiState == WIFI_CONNECTION_STATE_CONNECTED) {
      doc["ipAddress"] = "Acquiring IP...";
      doc["rssi"] = WiFi.RSSI();
    } else {
      doc["ipAddress"] = "0.0.0.0";
    }
    // ── MQTT ──
    doc["mqttStatus"] = (mqtt_get_connection_state() == MQTT_CONN_CONNECTED);
    // ── Fieldbus ──
    doc["activeTags"] = tag_count();
    doc["publisherStatus"] = (publisher_get_state() == PUBLISHER_STATE_RUNNING);
    // ── Config load and boot faults (ISS-001) ──
    JsonObject root = doc.as<JsonObject>();
    web_status_add_config(root, config_get_status());
    bool bootComplete = system_boot_is_complete();  // read before the status
    web_status_add_boot(root, system_get_boot_status(), bootComplete);

    size_t len = measureJson(doc);
    if (doc.overflowed() || len >= sizeof(gGetJson) ||
        serializeJson(doc, gGetJson, sizeof(gGetJson)) != len) {
      LOG_ERROR(MODULE, "/api/system response too large (%lu bytes)", (unsigned long)len);
      response->setCode(500);
      response->setContentType("application/json");
      response->setContent("{\"status\":\"error\",\"message\":\"System status too large\"}");
      return response->send();
    }
    response->setCode(200);
    response->setContentType("application/json");
    response->setContent(gGetJson);
    return response->send();
  })->addMiddleware(&basicAuth);

  // 7. Captive Portal Redirect rule
  server.onNotFound([](PsychicRequest *request, PsychicResponse *response) {
    response->setCode(302);
    response->addHeader("Location", "http://192.168.4.1/");
    return response->send();
  });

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
