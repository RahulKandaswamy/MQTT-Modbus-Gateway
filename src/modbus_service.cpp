#include <ModbusClientRTU.h>
#include <ModbusError.h>
#include "modbus_service.h"
#include "tag_registry.h"
#include "tag_runtime.h"
#include "tag_runtime_limit.h"  // generic log rate limiter (host-tested)
#include "logger.h"
#include "modbus_codec.h"
#include "modbus_liveness.h"   // "worker hung" rule (host-tested, ISS-043)
#include "system_events.h"
#include "event_service.h"
#include "system_health.h"     // system_restart()

#define MODULE "MODBUS"

static bool gInitialized = false;
static modbus_config_t gConfig;
static ModbusClientRTU modbus(21);
static SemaphoreHandle_t gModbusMutex = NULL;
static bool gModbusCommHealthy = true;

/* Rate limit of the lock-timeout log line; written under gLockLogMux. */
static tag_runtime_limit_t gLockLogLimit;
static portMUX_TYPE gLockLogMux = portMUX_INITIALIZER_UNLOCKED;

/* Rate limit of the "bad reply" log line (ISS-008): one limiter for all tags,
 * so a misconfigured bus logs one line per interval with the number left out;
 * written under gDecodeLogMux. */
#define MODBUS_DECODE_LOG_INTERVAL_MS 10000u
static tag_runtime_limit_t gDecodeLogLimit;
static portMUX_TYPE gDecodeLogMux = portMUX_INITIALIZER_UNLOCKED;

/* Rate limit of the "read refused" line (read with a non-read function code,
 * or a data type no read can produce): one limiter for all tags, because
 * acquisition asks again every scan; written under gReadRefusedLogMux. */
#define MODBUS_READ_REFUSED_LOG_INTERVAL_MS 10000u
static tag_runtime_limit_t gReadRefusedLogLimit;
static portMUX_TYPE gReadRefusedLogMux = portMUX_INITIALIZER_UNLOCKED;

/* Rate limit of the read-path lines that repeat every scan while the cause
 * lasts (ISS-043): eModbus refused the request (addRequest error, e.g.
 * REQUEST_QUEUE_FULL while the worker hangs) and "not initialised" (Modbus
 * init failed at boot, ISS-031). One limiter each for all tags; written under
 * its spinlock (modbus_read_request() is public, any task may call it). */
#define MODBUS_READ_FAIL_LOG_INTERVAL_MS 10000u
static tag_runtime_limit_t gAddRequestLogLimit;
static portMUX_TYPE gAddRequestLogMux = portMUX_INITIALIZER_UNLOCKED;
static tag_runtime_limit_t gNotInitLogLimit;
static portMUX_TYPE gNotInitLogMux = portMUX_INITIALIZER_UNLOCKED;

/* Liveness of the eModbus worker (ISS-043, modbus_liveness.h): millis() of
 * its last progress. Written by the worker (every onData / onError) and by
 * modbus_check_liveness() on the dispatcher task (whenever no request is
 * pending), so it is accessed under a spinlock (a plain store would do on
 * this CPU; the spinlock makes the two writers explicit). */
static uint32_t gLastProgressMs = 0;

/* The callback term of the limit (MODBUS_LIVENESS_CALLBACK_MS) assumes one
 * log line costs 2 x LOGGER_LOCK_TIMEOUT_MS. Its event_post() wait mirrors
 * eventPostTicksPeriod (500 ms, private to src/event_service.cpp): keep them
 * equal until that wait is exported. */
static_assert(MODBUS_LIVENESS_LOG_LINE_MS >= 2u * LOGGER_LOCK_TIMEOUT_MS,
              "the Modbus liveness callback term must cover one log line");
static portMUX_TYPE gProgressMux = portMUX_INITIALIZER_UNLOCKED;

static void note_progress(uint32_t now){
  portENTER_CRITICAL(&gProgressMux);
  gLastProgressMs = now;
  portEXIT_CRITICAL(&gProgressMux);
}

static uint32_t last_progress(void){
  portENTER_CRITICAL(&gProgressMux);
  uint32_t last = gLastProgressMs;
  portEXIT_CRITICAL(&gProgressMux);
  return last;
}

/* Records one event on a shared limiter; true if it should be logged now. */
static bool limit_take(tag_runtime_limit_t* lim, portMUX_TYPE* mux, uint32_t intervalMs,
                       uint32_t* suppressed){
  uint32_t now = millis();
  portENTER_CRITICAL(mux);
  bool report = tag_runtime_limit_take(lim, now, intervalMs, suppressed);
  portEXIT_CRITICAL(mux);
  return report;
}

/* Dispatcher task (not under any lock): logs a refused read, rate-limited. */
static void log_read_refused(const tag_config_t* tag, const char* reason){
  uint32_t now = millis();
  uint32_t suppressed = 0;
  portENTER_CRITICAL(&gReadRefusedLogMux);
  bool report = tag_runtime_limit_take(&gReadRefusedLogLimit, now,
                                       MODBUS_READ_REFUSED_LOG_INTERVAL_MS, &suppressed);
  portEXIT_CRITICAL(&gReadRefusedLogMux);
  if(report){
    LOG_ERROR(MODULE, "Read refused for tag %s: %s (fc %02X, data type %d) "
              "(%lu more refused reads since last report)",
              tag->name, reason, (unsigned)tag->sourceConfig.modbus.functionCode,
              (int)tag->dataType, (unsigned long)suppressed);
  }
}

/* eModbus worker task (a callback: no blocking beyond the bounded logger). */
void on_modbus_data(ModbusMessage response, uint32_t token){
  note_progress(millis());  // any reply, even for an unknown token, is progress

  const tag_config_t* tag = tag_find_by_id(token);
  if(tag == NULL){
    LOG_ERROR(MODULE, "Received data for unknown tag ID: %lu", token);
    return;
  }

  // Any reply, even one that does not decode, means the bus is alive.
  if(!gModbusCommHealthy) {
    gModbusCommHealthy = true;
    event_post(APP_EVENTS, APP_EVENT_MODBUS_NETWORK_UP, NULL, 0);
  }

  // The message is a std::vector (contiguous, no CRC) that lives for this
  // call; the decoder checks every length against it, so no copy is needed.
  const tag_modbus_config_t* mb = &tag->sourceConfig.modbus;
  tag_value_t value;
  const modbus_decode_result_t res =
      modbus_decode_read(response.data(), response.size(), mb->functionCode, mb->quantity,
                         tag->dataType, mb->wordOrder, &value);

  if(res == MODBUS_DECODE_WRITE_ECHO){
    // The echo of this tag's write (FC05/06/0F/10, same code as the tag's) is
    // not a read value: post nothing, the tag keeps its value and valid flag.
    // Write results are still not reported to the requester (ISS-009).
    return;
  }

  protocol_response_t p_resp;
  memset(&p_resp, 0, sizeof(p_resp));
  p_resp.tagId = token;
  if(res == MODBUS_DECODE_OK){
    p_resp.value = value;
    p_resp.status = SYS_OK;
  }
  else {
    p_resp.status = SYS_ERR_FAIL;  // acquisition marks the tag invalid
  }
  // Failures (queue full: logged there; acquisition stopping) only drop this
  // one reply; the next scan reads the tag again.
  (void)acquisition_post_response(&p_resp);

  if(res != MODBUS_DECODE_OK){
    uint32_t now = millis();
    uint32_t suppressed = 0;
    portENTER_CRITICAL(&gDecodeLogMux);
    bool report = tag_runtime_limit_take(&gDecodeLogLimit, now, MODBUS_DECODE_LOG_INTERVAL_MS,
                                         &suppressed);
    portEXIT_CRITICAL(&gDecodeLogMux);
    if(report){
      LOG_ERROR(MODULE, "Reply rejected for tag %s (%s, %u bytes, fc %02X), value invalid "
                "(%lu more since last report)",
                tag->name, modbus_decode_result_name(res), (unsigned)response.size(),
                (unsigned)(response.size() >= 2 ? response[1] : 0), (unsigned long)suppressed);
    }
  }
}

void on_modbus_error(Error error, uint32_t token) {
  note_progress(millis());  // a timeout or exception still ends a request

  LOG_ERROR(MODULE, "token %u, Modbus error: %u - %s", token, (int)error, (const char*)ModbusError(error));
  
  if(gModbusCommHealthy) {
    gModbusCommHealthy = false;
    event_post(APP_EVENTS, APP_EVENT_MODBUS_NETWORK_DOWN, NULL, 0);
    event_post(APP_EVENTS, APP_EVENT_SYSTEM_FAULT, NULL, 0);
  }

  protocol_response_t p_resp;
  p_resp.tagId = token;
  p_resp.status = SYS_ERR_FAIL;
  acquisition_post_response(&p_resp);
}

sys_status_t modbus_lock(void){
  if(!gInitialized) return SYS_ERR_INVALID_STATE;
  if(xSemaphoreTake(gModbusMutex, pdMS_TO_TICKS(MODBUS_LOCK_TIMEOUT_MS)) == pdTRUE){
    return SYS_OK;
  }

  // Not holding the mutex here, so logging is allowed; the limiter is shared
  // by all waiting tasks (spinlock for the few compares only).
  uint32_t now = millis();
  uint32_t suppressed = 0;
  portENTER_CRITICAL(&gLockLogMux);
  bool report = tag_runtime_limit_take(&gLockLogLimit, now, MODBUS_LOCK_LOG_INTERVAL_MS,
                                       &suppressed);
  portEXIT_CRITICAL(&gLockLogMux);
  if(report){
    LOG_ERROR(MODULE, "Lock not free after %lu ms, request skipped (%lu more since last report)",
              (unsigned long)MODBUS_LOCK_TIMEOUT_MS, (unsigned long)suppressed);
  }
  return SYS_ERR_TIMEOUT;
}

sys_status_t modbus_unlock(void){
  if(!gInitialized) return SYS_ERR_INVALID_STATE;
  // Giving a FreeRTOS mutex the caller does not hold trips a configASSERT
  // (priority disinheritance): refuse instead.
  if(xSemaphoreGetMutexHolder(gModbusMutex) != xTaskGetCurrentTaskHandle()){
    return SYS_ERR_INVALID_STATE;
  }
  if(xSemaphoreGive(gModbusMutex) != pdTRUE) return SYS_ERR_FAIL;
  return SYS_OK;
}

sys_status_t modbus_init(const modbus_config_t* cfg){
  if(gInitialized){
    LOG_ERROR(MODULE, "Invalid state");
    return SYS_ERR_INVALID_STATE;
  }

  if(cfg == NULL){
    LOG_ERROR(MODULE, "Invalid params");
    return SYS_ERR_INVALID_PARAM;
  }

  LOG_INFO(MODULE, "Initializing...");
  memcpy(&gConfig, cfg, sizeof(modbus_config_t));

  gModbusMutex = xSemaphoreCreateMutex();
  if(gModbusMutex == NULL){
    LOG_ERROR(MODULE, "Failed to create mutex");
    return SYS_ERR_NO_MEMORY;
  }

  RTUutils::prepareHardwareSerial(Serial1);
  Serial1.begin(gConfig.baudrate, gConfig.serialConfig, gConfig.rxPin, gConfig.txPin);
  modbus.setTimeout(gConfig.timeoutMs);
  modbus.onDataHandler(&on_modbus_data);
  modbus.onErrorHandler(&on_modbus_error);
  note_progress(millis());  // nothing pending yet: the liveness clock starts now
  modbus.begin(Serial1, 0);
  
  gInitialized = true;
  LOG_INFO(MODULE, "Initialized success (%lu baud, timeout %lu ms; worker restarted as hung "
           "after %lu ms without a reply while requests wait)",
           (unsigned long)gConfig.baudrate, (unsigned long)gConfig.timeoutMs,
           (unsigned long)modbus_liveness_limit_ms(gConfig.timeoutMs, gConfig.baudrate));
  return SYS_OK;
}

void modbus_check_liveness(void){
  if(!gInitialized) return;

  // Order matters: the stamp is read before the time, so last <= now and
  // now - last never wraps. A callback that stamps in between is not seen
  // this pass: the silence then looks longer by the read gap (microseconds,
  // far inside the limit's margin).
  const uint32_t last = last_progress();
  // Unlocked std::queue::size() in eModbus (see modbus_service.h): may be
  // off while the worker pops; the rule tolerates one wrong read.
  const uint32_t pending = modbus.pendingRequests();
  const uint32_t now = millis();

  if(pending == 0){
    // Idle bus: healthy. The dispatcher (this task) is the only producer, so
    // no request can be added before this store.
    note_progress(now);
    return;
  }
  if(!modbus_liveness_stuck(now, last, pending, gConfig.timeoutMs, gConfig.baudrate)) return;

  LOG_ERROR(MODULE, "eModbus worker hung: %lu requests pending, no reply for %lu ms "
            "(timeout %lu ms, %lu baud, limit %lu ms), restarting",
            (unsigned long)pending, (unsigned long)(now - last),
            (unsigned long)gConfig.timeoutMs, (unsigned long)gConfig.baudrate,
            (unsigned long)modbus_liveness_limit_ms(gConfig.timeoutMs, gConfig.baudrate));
  system_restart(SYSTEM_RESTART_HEALTH_WATCHDOG, "modbus");  // does not return
}

sys_status_t modbus_read_request(const protocol_request_t* request){
  if(!gInitialized) {
    // Repeats every scan for every Modbus tag when init failed: rate-limited.
    uint32_t suppressed = 0;
    if(limit_take(&gNotInitLogLimit, &gNotInitLogMux, MODBUS_READ_FAIL_LOG_INTERVAL_MS, &suppressed)){
      LOG_ERROR(MODULE, "Not initialised, read request for tag %s not sent "
                "(%lu more since last report)",
                (request != NULL && request->tag != NULL) ? request->tag->name : "?",
                (unsigned long)suppressed);
    }
    return SYS_ERR_INVALID_STATE;
  }
  if(request == NULL || request->tag == NULL) {
    LOG_ERROR(MODULE, "Invalid params");
    return SYS_ERR_INVALID_PARAM;
  }
  if(request->tag->source != TAG_SOURCE_MODBUS) {
    LOG_ERROR(MODULE, "Invalid tag source");
    return SYS_ERR_INVALID_PARAM;
  }

  const tag_modbus_config_t* cfg = &request->tag->sourceConfig.modbus;

  // A read must use a read code: addRequest(fc 06, address, quantity) would
  // write `quantity` into the register on every scan. Refused before the
  // lock; logged rate-limited because acquisition asks again every scan.
  if(!modbus_is_read_fc(cfg->functionCode)){
    log_read_refused(request->tag, "not a read function code (01-04)");
    return SYS_ERR_INVALID_PARAM;
  }
  // A STRING tag, or a numeric tag on FC01/02, could never decode (BAD_TYPE):
  // do not spend bus time on it every scan.
  if(!modbus_read_type_supported(request->tag->dataType, cfg->functionCode)){
    log_read_refused(request->tag, "data type cannot be read with this function code");
    return SYS_ERR_INVALID_PARAM;
  }

  // Every failure below logs its own line: the dispatcher does not log reads.
  Error err;
  sys_status_t lockSt = modbus_lock();  // SYS_ERR_TIMEOUT is logged there (rate-limited)
  if(lockSt != SYS_OK) return lockSt;
  err = modbus.addRequest(request->tag->tagId, cfg->slaveId, cfg->functionCode, cfg->address, cfg->quantity);
  if(modbus_unlock() != SYS_OK){
    LOG_ERROR(MODULE, "Unlock failed after read of tag %s", request->tag->name);  // not expected
    return SYS_ERR_FAIL;
  }

  if(err != SUCCESS){
    // E.g. REQUEST_QUEUE_FULL while the worker is slow or hung: repeats every
    // scan for every tag, so rate-limited.
    uint32_t suppressed = 0;
    if(limit_take(&gAddRequestLogLimit, &gAddRequestLogMux, MODBUS_READ_FAIL_LOG_INTERVAL_MS,
                  &suppressed)){
      LOG_ERROR(MODULE, "Read request for tag %s not queued: %02X - %s "
                "(%lu more since last report)",
                request->tag->name, (int)err, (const char *)ModbusError(err),
                (unsigned long)suppressed);
    }
    return SYS_ERR_FAIL;
  }
  return SYS_OK;
}

sys_status_t modbus_write_request(const protocol_request_t* request){
  if(!gInitialized){
    LOG_ERROR(MODULE, "Invalid state");
    return SYS_ERR_INVALID_STATE;
  }
  if(request == NULL || request->tag == NULL){
    LOG_ERROR(MODULE, "Invalid params");
    return SYS_ERR_INVALID_PARAM;
  }
  if(request->tag->source != TAG_SOURCE_MODBUS){
    LOG_ERROR(MODULE, "Invalid tag source");
    return SYS_ERR_INVALID_PARAM;
  }

  const tag_modbus_config_t *cfg = &request->tag->sourceConfig.modbus;
  uint16_t regs[2] = {0};

  if(cfg->quantity == 0 || cfg->quantity > 2) {
    LOG_ERROR(MODULE, "Invalid quantity");
    return SYS_ERR_INVALID_PARAM;
  }

  // The function code must carry exactly this type: FC06 would write only one
  // half of a 32-bit value, BOOL through FC06/10 is never encoded (always 0),
  // FC05 for a numeric tag would switch the coil from a byte of the number.
  // Commands are not periodic, so this is logged every time.
  if(!modbus_write_fc_fits(cfg->functionCode, request->tag->dataType, cfg->quantity)){
    LOG_ERROR(MODULE, "Write refused for tag %s: function code %02X cannot write data type %d "
              "with quantity %u", request->tag->name, (unsigned)cfg->functionCode,
              (int)request->tag->dataType, (unsigned)cfg->quantity);
    return SYS_ERR_INVALID_PARAM;
  }

  // The 32-bit encoders refuse an unknown word order (never a silent ABCD).
  bool encoded = true;
  switch(request->tag->dataType){
    case TAG_UINT16: encode_uint16(&request->value, regs); break;
    case TAG_INT16:  encode_int16(&request->value, regs); break;
    case TAG_UINT32: encoded = encode_uint32(&request->value, cfg->wordOrder, regs); break;
    case TAG_INT32:  encoded = encode_int32(&request->value, cfg->wordOrder, regs); break;
    case TAG_FLOAT32: encoded = encode_float32(&request->value, cfg->wordOrder, regs); break;
    case TAG_BOOL: break; // Handled below
    default: return SYS_ERR_FAIL;
  }
  if(!encoded){
    LOG_ERROR(MODULE, "Write refused for tag %s: unknown word order %d",
              request->tag->name, (int)cfg->wordOrder);
    return SYS_ERR_INVALID_PARAM;
  }

  Error err;
  if(cfg->functionCode == 0x06){
    sys_status_t lockSt = modbus_lock();  // SYS_ERR_TIMEOUT is logged there
    if(lockSt != SYS_OK) return lockSt;
    err = modbus.addRequest(request->tag->tagId, cfg->slaveId, 0x06, cfg->address, regs[0]);
    if(modbus_unlock() != SYS_OK) return SYS_ERR_FAIL;
  }
  else if(cfg->functionCode == 0x10){
    sys_status_t lockSt = modbus_lock();  // SYS_ERR_TIMEOUT is logged there
    if(lockSt != SYS_OK) return lockSt;
    err = modbus.addRequest(request->tag->tagId, cfg->slaveId, 0x10, cfg->address, cfg->quantity, cfg->quantity * 2, regs);
    if(modbus_unlock() != SYS_OK) return SYS_ERR_FAIL;
  }
  else if(cfg->functionCode == 0x05){
    sys_status_t lockSt = modbus_lock();  // SYS_ERR_TIMEOUT is logged there
    if(lockSt != SYS_OK) return lockSt;
    uint16_t coilValue = request->value.bv ? 0xFF00 : 0x0000;
    err = modbus.addRequest(request->tag->tagId, cfg->slaveId, 0x05, cfg->address, coilValue);
    if(modbus_unlock() != SYS_OK) return SYS_ERR_FAIL;
  }
  else{
    err = ILLEGAL_FUNCTION;
  }

  if(err != SUCCESS){
    LOG_ERROR(MODULE, "Write error: %02X - %s", (int)err, (const char *)ModbusError(err));
    return SYS_ERR_FAIL;
  }
  return SYS_OK;
}