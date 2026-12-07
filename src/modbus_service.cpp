#include <ModbusClientRTU.h>
#include <ModbusError.h>
#include "modbus_service.h"
#include "tag_registry.h"
#include "tag_runtime.h"
#include "tag_runtime_limit.h"  // generic log rate limiter (host-tested)
#include "logger.h"
#include "modbus_codec.h"
#include "system_events.h"
#include "event_service.h"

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

/* Rate limit of the "read refused: not a read function code" line (one limiter
 * for all tags); written under gReadFcLogMux. */
#define MODBUS_READ_FC_LOG_INTERVAL_MS 10000u
static tag_runtime_limit_t gReadFcLogLimit;
static portMUX_TYPE gReadFcLogMux = portMUX_INITIALIZER_UNLOCKED;

/* Copies the reply into a bounded buffer and decodes it with the host-tested
 * modbus_decode_read() (all checks and word orders live there). noinline keeps
 * the 253-byte buffer out of the caller's frame while it logs (the eModbus
 * worker has a 4 KB stack). */
static __attribute__((noinline)) modbus_decode_result_t decode_reply(ModbusMessage& response,
                                                                    const tag_config_t* tag,
                                                                    tag_value_t* out){
  uint8_t frame[MODBUS_READ_RESPONSE_MAX];
  const size_t len = response.size();
  // Longer than any valid read reply: an error, never a buffer overflow.
  if(len > sizeof(frame)) return MODBUS_DECODE_LONG;
  if(len > 0) memcpy(frame, response.data(), len);
  const tag_modbus_config_t* mb = &tag->sourceConfig.modbus;
  return modbus_decode_read(frame, len, mb->functionCode, mb->quantity, tag->dataType,
                            mb->wordOrder, out);
}

/* eModbus worker task (a callback: no blocking beyond the bounded logger). */
void on_modbus_data(ModbusMessage response, uint32_t token){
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

  tag_value_t value;
  const modbus_decode_result_t res = decode_reply(response, tag, &value);

  if(res == MODBUS_DECODE_WRITE_ECHO){
    // A write reply (FC05/06/0F/10) is not a read value: post nothing, the
    // tag keeps its value and valid flag. Write results are still not
    // reported to the requester (ISS-009).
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
      LOG_ERROR(MODULE, "Bad reply for tag %s (%s, %u bytes, fc %02X), value invalid "
                "(%lu more since last report)",
                tag->name, modbus_decode_result_name(res), (unsigned)response.size(),
                (unsigned)(response.size() >= 2 ? response[1] : 0), (unsigned long)suppressed);
    }
  }
}

void on_modbus_error(Error error, uint32_t token) {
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
  modbus.begin(Serial1, 0);
  
  gInitialized = true;
  LOG_INFO(MODULE, "Initialized success");
  return SYS_OK;
}

sys_status_t modbus_read_request(const protocol_request_t* request){
  if(!gInitialized) {
    LOG_ERROR(MODULE, "Invalid state");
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
    uint32_t now = millis();
    uint32_t suppressed = 0;
    portENTER_CRITICAL(&gReadFcLogMux);
    bool report = tag_runtime_limit_take(&gReadFcLogLimit, now, MODBUS_READ_FC_LOG_INTERVAL_MS,
                                         &suppressed);
    portEXIT_CRITICAL(&gReadFcLogMux);
    if(report){
      LOG_ERROR(MODULE, "Read refused for tag %s: function code %02X is not a read code (01-04) "
                "(%lu more since last report)",
                request->tag->name, (unsigned)cfg->functionCode, (unsigned long)suppressed);
    }
    return SYS_ERR_INVALID_PARAM;
  }

  Error err;
  sys_status_t lockSt = modbus_lock();  // SYS_ERR_TIMEOUT is logged there
  if(lockSt != SYS_OK) return lockSt;
  err = modbus.addRequest(request->tag->tagId, cfg->slaveId, cfg->functionCode, cfg->address, cfg->quantity);
  if(modbus_unlock() != SYS_OK) return SYS_ERR_FAIL;

  if(err != SUCCESS){
    LOG_ERROR(MODULE, "Error creating request: %02X - %s", (int)err, (const char *)ModbusError(err));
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