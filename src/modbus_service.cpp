#include <ModbusClientRTU.h>
#include <ModbusError.h>
#include "modbus_service.h"
#include "tag_registry.h"
#include "tag_runtime.h"
#include "tag_runtime_limit.h"  // generic log rate limiter (host-tested)
#include "logger.h"
#include "modbus_codec.h"
#include "modbus_liveness.h"   // "worker hung" rule (host-tested, ISS-043)
#include "modbus_health.h"     // per-slave health (host-tested, ISS-010)
#include "modbus_token.h"      // read / write tokens, reply routing (host-tested, ISS-009)
#include "modbus_write_log.h"  // write result lines: values, limit (host-tested, ISS-009)
#include "system_events.h"
#include "event_service.h"
#include "system_health.h"     // system_restart()

#define MODULE "MODBUS"

/* modbus_health.h mirrors the eModbus error codes it classifies. */
static_assert(MODBUS_ERR_SUCCESS == SUCCESS && MODBUS_ERR_ILLEGAL_FUNCTION == ILLEGAL_FUNCTION &&
              MODBUS_ERR_ILLEGAL_DATA_ADDRESS == ILLEGAL_DATA_ADDRESS &&
              MODBUS_ERR_ILLEGAL_DATA_VALUE == ILLEGAL_DATA_VALUE &&
              MODBUS_ERR_SERVER_DEVICE_FAILURE == SERVER_DEVICE_FAILURE &&
              MODBUS_ERR_ACKNOWLEDGE == ACKNOWLEDGE && MODBUS_ERR_SERVER_DEVICE_BUSY == SERVER_DEVICE_BUSY &&
              MODBUS_ERR_NEGATIVE_ACKNOWLEDGE == NEGATIVE_ACKNOWLEDGE &&
              MODBUS_ERR_MEMORY_PARITY_ERROR == MEMORY_PARITY_ERROR &&
              MODBUS_ERR_GATEWAY_PATH_UNAVAIL == GATEWAY_PATH_UNAVAIL &&
              MODBUS_ERR_GATEWAY_TARGET_NO_RESP == GATEWAY_TARGET_NO_RESP,
              "modbus_health.h exception codes differ from eModbus");
static_assert(MODBUS_ERR_TIMEOUT == TIMEOUT && MODBUS_ERR_INVALID_SERVER == INVALID_SERVER &&
              MODBUS_ERR_CRC_ERROR == CRC_ERROR && MODBUS_ERR_FC_MISMATCH == FC_MISMATCH &&
              MODBUS_ERR_SERVER_ID_MISMATCH == SERVER_ID_MISMATCH &&
              MODBUS_ERR_PACKET_LENGTH_ERROR == PACKET_LENGTH_ERROR &&
              MODBUS_ERR_PARAMETER_COUNT_ERROR == PARAMETER_COUNT_ERROR &&
              MODBUS_ERR_PARAMETER_LIMIT_ERROR == PARAMETER_LIMIT_ERROR &&
              MODBUS_ERR_REQUEST_QUEUE_FULL == REQUEST_QUEUE_FULL &&
              MODBUS_ERR_ILLEGAL_IP_OR_PORT == ILLEGAL_IP_OR_PORT &&
              MODBUS_ERR_IP_CONNECTION_FAILED == IP_CONNECTION_FAILED &&
              MODBUS_ERR_TCP_HEAD_MISMATCH == TCP_HEAD_MISMATCH &&
              MODBUS_ERR_EMPTY_MESSAGE == EMPTY_MESSAGE && MODBUS_ERR_ASCII_FRAME_ERR == ASCII_FRAME_ERR &&
              MODBUS_ERR_ASCII_CRC_ERR == ASCII_CRC_ERR &&
              MODBUS_ERR_ASCII_INVALID_CHAR == ASCII_INVALID_CHAR &&
              MODBUS_ERR_BROADCAST_ERROR == BROADCAST_ERROR &&
              MODBUS_ERR_UNDEFINED_ERROR == UNDEFINED_ERROR,
              "modbus_health.h library error codes differ from eModbus");

static bool gInitialized = false;
static modbus_config_t gConfig;
static ModbusClientRTU modbus(21);
static SemaphoreHandle_t gModbusMutex = NULL;

/* Per-slave health (ISS-010, modbus_health.h), including the per-slave limit
 * of the UP/DOWN log lines. Recorded by the eModbus worker (callbacks), read
 * and changed by the acquisition task (modbus_poll_decision,
 * modbus_probe_cancel), the dispatcher task (modbus_read_request,
 * modbus_report_health): always under gHealthMux, for the microseconds of one
 * modbus_health_* call (O(1), or O(slaves) for the deferred log); registry
 * scans and logging outside it. Filled in modbus_init() before the worker
 * starts; empty (everything polled) if init failed. */
static modbus_health_t gHealth;
static portMUX_TYPE gHealthMux = portMUX_INITIALIZER_UNLOCKED;

/* Rate limit of the per-error line in on_modbus_error (ISS-046): one limiter
 * for all tags; the slave transitions say which slave is dead. */
#define MODBUS_ERROR_LOG_INTERVAL_MS 10000u
static tag_runtime_limit_t gErrorLogLimit;
static portMUX_TYPE gErrorLogMux = portMUX_INITIALIZER_UNLOCKED;

/* Write result lines (ISS-009, modbus_write_log.h): the values of the writes
 * still waiting for their reply (in queue order), and the per-tag line limit
 * (burst of MODBUS_WRITE_LOG_BURST per MODBUS_WRITE_LOG_INTERVAL_MS, separate
 * from the read limiters above; a failure left out is reported by the tag's
 * next line or by modbus_report_health, so it is never the silent last event).
 * Written by the dispatcher task (modbus_write_request: values; the flush in
 * modbus_report_health) and the eModbus worker (results): always under
 * gWriteLogMux, for one modbus_write_* call (O(slots)); logging outside it. */
static modbus_write_values_t gWriteValues;
static modbus_write_log_t gWriteLog;
static portMUX_TYPE gWriteLogMux = portMUX_INITIALIZER_UNLOCKED;

/* Bus event state (modbus_health.h), dispatcher task only (modbus_report_health). */
static modbus_bus_event_state_t gBusEvent;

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
 * log line costs 2 x LOGGER_LOCK_TIMEOUT_MS; the callbacks write at most 3
 * lines and post no events since ISS-010 (the term keeps its old, larger
 * value as margin). */
static_assert(MODBUS_LIVENESS_LOG_LINE_MS >= 2u * LOGGER_LOCK_TIMEOUT_MS,
              "the Modbus liveness callback term must cover one log line");
static_assert(MODBUS_BUS_EVENT_LOG_LINE_MS >= 2u * LOGGER_LOCK_TIMEOUT_MS,
              "the bus event bound must cover one log line");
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

/* protocol_fail_t for a temporary / final failure (ISS-048, modbus_health.h). */
static protocol_fail_t fail_kind(bool temporary){
  return temporary ? PROTOCOL_FAIL_TEMPORARY : PROTOCOL_FAIL_FINAL;
}

/* Kind reported for a failure of `tag` (ISS-048): temporary only while its
 * slave is tracked (an untracked slave never goes DOWN, so its failures are
 * final; modbus_health_fail_temporary). Any task; one spinlock. */
static protocol_fail_t fail_for_tag(const tag_config_t* tag, bool temporary){
  if(!temporary) return PROTOCOL_FAIL_FINAL;  // final whatever the slave: no lock
  portENTER_CRITICAL(&gHealthMux);
  const bool t = modbus_health_fail_temporary(&gHealth, tag, temporary);
  portEXIT_CRITICAL(&gHealthMux);
  return fail_kind(t);
}

/* Writes the kind of a local read failure to *out (may be NULL). */
static void set_fail(protocol_fail_t* out, protocol_fail_t kind){
  if(out != NULL) *out = kind;
}

/* "no-answer" / "bad replies" for a failure kind in a log line. */
static const char* fail_kind_text(modbus_outcome_t kind){
  return kind == MODBUS_OUTCOME_NO_REPLY ? "no-answer" : "bad replies";
}

/* Gives back the probe `tag` took if it is still outstanding (the read never
 * reached the bus). Any task; one spinlock. */
static void probe_give_back(const tag_config_t* tag){
  if(!modbus_health_tag_tracked(tag)) return;
  portENTER_CRITICAL(&gHealthMux);
  (void)modbus_health_probe_cancel(&gHealth, tag->sourceConfig.modbus.slaveId, tag->tagId);
  portEXIT_CRITICAL(&gHealthMux);
}

/* eModbus worker task: records the outcome of one request to the tag's slave
 * (ISS-010) and logs a slave UP/DOWN change, limited per slave (at most one
 * line per MODBUS_HEALTH_LOG_INTERVAL_MS; changes left out are reported with
 * the slave's state by modbus_report_health). No event posts here (they could
 * wait 500 ms on the worker). Reads and writes count the same (ISS-009).
 * LOCAL and NEUTRAL outcomes are not recorded; a LOCAL one of a read gives
 * the tag's probe back (a write never carries a probe). */
static void health_record(const tag_config_t* tag, modbus_outcome_t outcome, uint8_t failCode,
                          bool isWrite){
  if(tag == NULL || tag->source != TAG_SOURCE_MODBUS) return;
  if(outcome == MODBUS_OUTCOME_LOCAL){
    if(!isWrite) probe_give_back(tag);
    return;
  }
  const uint32_t now = millis();
  modbus_health_transition_t t;
  portENTER_CRITICAL(&gHealthMux);
  modbus_health_record(&gHealth, tag->sourceConfig.modbus.slaveId, outcome, failCode, now, &t);
  portEXIT_CRITICAL(&gHealthMux);
  if(t.change == MODBUS_HEALTH_NO_CHANGE || !t.log) return;

  if(t.change == MODBUS_HEALTH_WENT_DOWN){
    LOG_WARN(MODULE, "Slave %u DOWN after %u %s (%s), probing every %lu s, doubling up to %lu s "
             "(%u earlier changes of this slave not logged)",
             (unsigned)t.slaveId, (unsigned)t.failCount, fail_kind_text(t.failKind),
             modbus_health_error_name(t.failCode), (unsigned long)(t.probeMs / 1000u),
             (unsigned long)(MODBUS_SLAVE_PROBE_MAX_MS / 1000u), (unsigned)t.notLogged);
  }
  else {
    LOG_INFO(MODULE, "Slave %u UP again after %lu s (%u earlier changes of this slave not logged)",
             (unsigned)t.slaveId, (unsigned long)(t.downForMs / 1000u), (unsigned)t.notLogged);
  }
}

/* Slave ID of a tag for log lines (0 if unknown or not Modbus). */
static unsigned tag_slave_for_log(const tag_config_t* tag){
  return (tag != NULL && tag->source == TAG_SOURCE_MODBUS) ? (unsigned)tag->sourceConfig.modbus.slaveId
                                                           : 0u;
}

/* eModbus worker: ends the oldest outstanding write (its value goes to
 * *value; called for every write reply, also of an unknown tag, so the value
 * order stays aligned) and decides whether its line is logged
 * (modbus_write_log.h). failCode: eModbus error, or a modbus_decode_result_t
 * if failIsDecode. One spinlock. */
static modbus_write_line_t write_result(uint32_t tagId, bool failed, uint8_t failCode,
                                        bool failIsDecode, modbus_write_value_t* value){
  const uint32_t now = millis();
  portENTER_CRITICAL(&gWriteLogMux);
  *value = modbus_write_values_result(&gWriteValues, tagId);
  const modbus_write_line_t line =
      modbus_write_log_result(&gWriteLog, tagId, failed, value, failCode, failIsDecode, now);
  portEXIT_CRITICAL(&gWriteLogMux);
  return line;
}

/* Text of an eModbus error code or decode result for a write line. */
static void write_fail_text(uint8_t failCode, bool failIsDecode, char* buf, size_t len){
  if(failIsDecode){
    snprintf(buf, len, "unexpected reply (%s)",
             modbus_decode_result_name((modbus_decode_result_t)failCode));
  }
  else {
    snprintf(buf, len, "Modbus error %02X - %s", (unsigned)failCode,
             (const char*)ModbusError((Error)failCode));
  }
}

/* eModbus worker task (a callback: no blocking beyond the bounded logger).
 * The token says read or write (ISS-009, modbus_token.h): a read reply goes
 * to acquisition (value or failure); a write reply is only logged (one INFO
 * line for the echo, one WARN line for anything else, with the written value;
 * limit in modbus_write_log.h) and posts nothing, so the tag keeps its read
 * value and its pending read. Both count for the slave's health. */
void on_modbus_data(ModbusMessage response, uint32_t token){
  note_progress(millis());  // any reply, even for an unknown token, is progress

  const bool isWrite = modbus_token_is_write(token);
  const uint32_t tagId = modbus_token_tag_id(token);
  const tag_config_t* tag = tag_find_by_id(tagId);
  if(tag == NULL){
    if(isWrite){
      // Still ends the oldest outstanding write (keeps the value order).
      portENTER_CRITICAL(&gWriteLogMux);
      (void)modbus_write_values_result(&gWriteValues, tagId);
      portEXIT_CRITICAL(&gWriteLogMux);
    }
    LOG_ERROR(MODULE, "Received data for unknown tag ID: %lu (%s)", (unsigned long)tagId,
              isWrite ? "write" : "read");
    return;
  }

  // The message is a std::vector (contiguous, no CRC) that lives for this
  // call; the decoder checks every length against it, so no copy is needed.
  // A write is decoded with the tag's function code too (the code it was
  // sent with): only its echo is WRITE_ECHO.
  const tag_modbus_config_t* mb = &tag->sourceConfig.modbus;
  tag_value_t value;
  const modbus_decode_result_t res =
      modbus_decode_read(response.data(), response.size(), mb->functionCode, mb->quantity,
                         tag->dataType, mb->wordOrder, &value);

  // Any reply that reached here, even one that does not decode, means the
  // slave is alive (eModbus checked its CRC, server ID and function code).
  health_record(tag, modbus_health_classify_decode(res), 0, isWrite);

  const modbus_reply_route_t route = modbus_reply_route_data(isWrite, res);
  if(route == MODBUS_REPLY_WRITE_CONFIRMED || route == MODBUS_REPLY_WRITE_FAILED){
    // A write result is not a read value: nothing goes to acquisition.
    // Reporting it over MQTT waits for Q-003.
    const bool failed = (route == MODBUS_REPLY_WRITE_FAILED);
    modbus_write_value_t written;
    const modbus_write_line_t line = write_result(tagId, failed, (uint8_t)res, true, &written);
    if(!line.log) return;  // counted: the next line or the flush reports it
    char valueText[MODBUS_WRITE_VALUE_TEXT_MAX];
    char notLogged[MODBUS_WRITE_NOT_LOGGED_TEXT_MAX];
    (void)modbus_write_value_text(&written, valueText, sizeof(valueText));
    (void)modbus_write_not_logged_text(line.notLoggedFail, line.notLoggedOk,
                                       line.lastNotLoggedFailed, notLogged, sizeof(notLogged));
    if(!failed){
      LOG_INFO(MODULE, "Write %s to %s confirmed by slave %u%s", valueText, tag->name,
               tag_slave_for_log(tag), notLogged);
    }
    else {
      // E.g. a reply with another function code or a read-shaped reply: the
      // write is not confirmed, and no value is taken from it.
      LOG_WARN(MODULE, "Write %s to %s failed: unexpected reply from slave %u (%s, %u bytes, fc %02X)%s",
               valueText, tag->name, tag_slave_for_log(tag), modbus_decode_result_name(res),
               (unsigned)response.size(), (unsigned)(response.size() >= 2 ? response[1] : 0),
               notLogged);
    }
    return;
  }

  protocol_response_t p_resp;
  memset(&p_resp, 0, sizeof(p_resp));
  p_resp.tagId = tagId;  // never the write bit (only reads reach here)
  if(route == MODBUS_REPLY_POST_VALUE){
    p_resp.value = value;
    p_resp.status = SYS_OK;
  }
  else {
    // The slave answered and the answer is not a value (a write echo for a
    // read token included: a read never expects one): final, acquisition
    // marks the tag invalid at once (ISS-048).
    p_resp.status = SYS_ERR_FAIL;
    p_resp.fail = fail_for_tag(tag, modbus_fail_is_temporary_decode(res));
  }
  // Failures (queue full: logged there; acquisition stopping) only drop this
  // one reply; the next scan reads the tag again.
  (void)acquisition_post_response(&p_resp);

  if(route != MODBUS_REPLY_POST_VALUE){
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

/* eModbus worker task (a callback): a timeout, an exception or a bad reply
 * for one request. Counts for or against the slave, reads and writes alike
 * (ISS-010; a SERVER_ID_MISMATCH counts neither way but is still logged).
 * A read: posts the failure to acquisition with its kind (ISS-048: a timeout
 * or broken frame is temporary and keeps the last good value, a refusing
 * exception is final and invalidates the tag) and logs one ERROR line per
 * MODBUS_ERROR_LOG_INTERVAL_MS for all tags (ISS-046). A write (ISS-009):
 * posts nothing (the tag keeps its read value, valid flag, timestamp and
 * pending read) and logs one WARN line with the written value, limited per
 * tag only (burst, modbus_write_log.h): a line left out is reported by the
 * tag's next line or by modbus_report_health, so a failed command is always
 * visible. Posts no events. */
void on_modbus_error(Error error, uint32_t token) {
  note_progress(millis());  // a timeout or exception still ends a request

  const bool isWrite = modbus_token_is_write(token);
  const uint32_t tagId = modbus_token_tag_id(token);
  const tag_config_t* tag = tag_find_by_id(tagId);
  const uint8_t code = (uint8_t)error;
  health_record(tag, modbus_health_classify_error(code), code, isWrite);

  const char* name = (tag != NULL && tag->name != NULL) ? tag->name : "?";
  uint32_t suppressed = 0;

  if(modbus_reply_route_error(isWrite) == MODBUS_REPLY_WRITE_FAILED){
    modbus_write_value_t written;
    const modbus_write_line_t line = write_result(tagId, true, code, false, &written);
    if(!line.log) return;  // counted: the next line or the flush reports it
    char valueText[MODBUS_WRITE_VALUE_TEXT_MAX];
    char notLogged[MODBUS_WRITE_NOT_LOGGED_TEXT_MAX];
    (void)modbus_write_value_text(&written, valueText, sizeof(valueText));
    (void)modbus_write_not_logged_text(line.notLoggedFail, line.notLoggedOk,
                                       line.lastNotLoggedFailed, notLogged, sizeof(notLogged));
    LOG_WARN(MODULE, "Write %s to %s (tag ID %lu, slave %u) failed: Modbus error %02X - %s%s",
             valueText, name, (unsigned long)tagId, tag_slave_for_log(tag), (unsigned)code,
             (const char*)ModbusError(error), notLogged);
    return;
  }

  if(limit_take(&gErrorLogLimit, &gErrorLogMux, MODBUS_ERROR_LOG_INTERVAL_MS, &suppressed)){
    LOG_ERROR(MODULE, "Tag %s (slave %u, token %lu): Modbus error %02X - %s "
              "(%lu more errors since last report)",
              name, tag_slave_for_log(tag), (unsigned long)token, (unsigned)code,
              (const char*)ModbusError(error), (unsigned long)suppressed);
  }

  protocol_response_t p_resp;
  memset(&p_resp, 0, sizeof(p_resp));
  p_resp.tagId = tagId;
  p_resp.status = SYS_ERR_FAIL;
  // Final for an unknown token or a tag of an untracked slave.
  p_resp.fail = fail_for_tag(tag, modbus_fail_is_temporary_error(code));
  // Failures (queue full: logged there, rate-limited) drop only this reply.
  (void)acquisition_post_response(&p_resp);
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

  // Slave health table (ISS-010), filled before the eModbus worker starts.
  // The registry is loaded before this step and does not change until reboot.
  uint8_t tracked = 0;
  uint16_t untracked = 0;
  portENTER_CRITICAL(&gHealthMux);
  modbus_health_reset(&gHealth);
  portEXIT_CRITICAL(&gHealthMux);
  for(uint16_t i = 0; i < tag_count(); i++){
    const tag_config_t* tag = tag_get_at(i);
    if(!modbus_health_tag_tracked(tag)) continue;
    portENTER_CRITICAL(&gHealthMux);
    (void)modbus_health_add_slave(&gHealth, tag->sourceConfig.modbus.slaveId);
    tracked = gHealth.count;
    untracked = gHealth.untracked;
    portEXIT_CRITICAL(&gHealthMux);
  }
  LOG_INFO(MODULE, "Slave health: %u slaves polled; a slave is skipped after %u failed requests "
           "in a row and probed every %lu s .. %lu s until it answers",
           (unsigned)tracked, (unsigned)MODBUS_SLAVE_DOWN_AFTER,
           (unsigned long)(MODBUS_SLAVE_PROBE_FIRST_MS / 1000u),
           (unsigned long)(MODBUS_SLAVE_PROBE_MAX_MS / 1000u));
  if(untracked > 0){
    LOG_WARN(MODULE, "Slave health: %u more slave IDs beyond the %u tracked are always polled, "
             "and the bus is never reported down", (unsigned)untracked,
             (unsigned)MODBUS_HEALTH_MAX_SLAVES);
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

modbus_poll_t modbus_poll_decision(const tag_config_t* tag, uint32_t nowMs){
  // A tag whose read never reaches the bus (not Modbus, write-only, refused
  // function code or type) must never take a probe: POLL, table untouched.
  if(!modbus_health_tag_tracked(tag)) return MODBUS_POLL;
  const uint8_t slaveId = tag->sourceConfig.modbus.slaveId;

  bool hasLast = false;
  uint32_t lastTagId = 0;
  portENTER_CRITICAL(&gHealthMux);
  const bool due = modbus_health_probe_due(&gHealth, slaveId, nowMs, &hasLast, &lastTagId);
  portEXIT_CRITICAL(&gHealthMux);

  // Only while a probe is due: which tag the rotation gives it to, from the
  // registry (read-only after boot), outside the spinlock. O(tags).
  uint32_t nextTagId = tag->tagId;
  if(due){
    (void)modbus_health_next_probe_tag(tag_get_at, tag_count(), slaveId, hasLast, lastTagId,
                                       &nextTagId);
  }

  // The state may have changed in between (a reply made the slave UP, or a
  // probe was given back): decide checks everything again.
  portENTER_CRITICAL(&gHealthMux);
  modbus_poll_t d = modbus_health_decide_tag(&gHealth, tag, nextTagId, nowMs);
  portEXIT_CRITICAL(&gHealthMux);
  return d;
}

void modbus_probe_cancel(const tag_config_t* tag){
  probe_give_back(tag);
}

bool modbus_slave_is_down(uint8_t slaveId){
  portENTER_CRITICAL(&gHealthMux);
  bool down = modbus_health_is_down(&gHealth, slaveId);
  portEXIT_CRITICAL(&gHealthMux);
  return down;
}

bool modbus_take_went_down(uint8_t out[MODBUS_SLAVE_BITMAP_BYTES]){
  portENTER_CRITICAL(&gHealthMux);
  const bool any = modbus_health_take_went_down(&gHealth, out);  // 32 bytes
  portEXIT_CRITICAL(&gHealthMux);
  return any;
}

uint32_t modbus_slave_generation(void){
  portENTER_CRITICAL(&gHealthMux);
  uint32_t gen = modbus_health_generation(&gHealth);
  portEXIT_CRITICAL(&gHealthMux);
  return gen;
}

/* Dispatcher task (modbus_report_health): at most one summary line for a tag
 * whose failed writes were left out by the burst limit and no line followed
 * (modbus_write_log_take_flush), so a failure is never the silent last
 * event. True if a line was written. */
static bool report_write_flush(uint32_t now){
  modbus_write_flush_t f;
  portENTER_CRITICAL(&gWriteLogMux);
  const bool got = modbus_write_log_take_flush(&gWriteLog, now, &f);
  portEXIT_CRITICAL(&gWriteLogMux);
  if(!got) return false;

  const tag_config_t* tag = tag_find_by_id(f.tagId);  // registry: read-only after boot
  char valueText[MODBUS_WRITE_VALUE_TEXT_MAX];
  char failText[80];
  (void)modbus_write_value_text(&f.failValue, valueText, sizeof(valueText));
  write_fail_text(f.failCode, f.failIsDecode, failText, sizeof(failText));
  LOG_WARN(MODULE, "Write to %s (tag ID %lu, slave %u): %lu failed and %lu confirmed writes not "
           "logged since the last line for this tag, the last one %s; last failure: write %s, %s",
           (tag != NULL && tag->name != NULL) ? tag->name : "?", (unsigned long)f.tagId,
           tag_slave_for_log(tag), (unsigned long)f.notLoggedFail, (unsigned long)f.notLoggedOk,
           f.lastNotLoggedFailed ? "failed" : "confirmed", valueText, failText);
  return true;
}

bool modbus_report_health(void){
  if(!gInitialized) return false;

  const uint32_t now = millis();
  portENTER_CRITICAL(&gHealthMux);
  const bool allDown = modbus_health_all_down(&gHealth);
  const unsigned slaves = gHealth.count;
  portEXIT_CRITICAL(&gHealthMux);

  const modbus_bus_event_t ev = modbus_bus_event_next(&gBusEvent, allDown, now);
  if(ev != MODBUS_BUS_EVENT_NONE){
    // At most one event_post (MODBUS_BUS_EVENT_POST_WAIT_MS, plus its own line
    // on failure) and one line of ours: MODBUS_BUS_EVENT_MAX_MS.
    const bool down = (ev == MODBUS_BUS_EVENT_DOWN);
    sys_status_t st = event_post(APP_EVENTS,
                                 down ? APP_EVENT_MODBUS_NETWORK_DOWN : APP_EVENT_MODBUS_NETWORK_UP,
                                 NULL, 0);
    modbus_bus_event_result(&gBusEvent, ev, st == SYS_OK, now);
    if(st != SYS_OK){
      LOG_WARN(MODULE, "Modbus bus %s event not posted (%d), retry in %lu s",
               down ? "down" : "up", (int)st, (unsigned long)(MODBUS_BUS_EVENT_RETRY_MS / 1000u));
    }
    else if(down){
      LOG_WARN(MODULE, "All %u slaves DOWN: Modbus bus down (check cable, adapter, baud rate)",
               slaves);
    }
    else {
      LOG_INFO(MODULE, "A slave answers again: Modbus bus up");
    }
    return true;
  }

  // No event this pass: at most one deferred slave line (a slave whose
  // changes were left out by the per-slave log limit).
  modbus_health_log_t l;
  portENTER_CRITICAL(&gHealthMux);
  const bool got = modbus_health_take_deferred_log(&gHealth, now, &l);
  portEXIT_CRITICAL(&gHealthMux);
  if(!got) return report_write_flush(now);
  if(l.down){
    LOG_WARN(MODULE, "Slave %u is DOWN (last failure: %s, %s; %u changes not logged)",
             (unsigned)l.slaveId, fail_kind_text(l.failKind), modbus_health_error_name(l.failCode),
             (unsigned)l.notLogged);
  }
  else {
    LOG_INFO(MODULE, "Slave %u is UP (%u changes not logged)", (unsigned)l.slaveId,
             (unsigned)l.notLogged);
  }
  return true;
}

sys_status_t modbus_read_request(const protocol_request_t* request, protocol_fail_t* fail){
  // Every return below sets *fail (ISS-048; table in modbus_health.h).
  set_fail(fail, PROTOCOL_FAIL_FINAL);
  if(!gInitialized) {
    // Lasts until reboot: final (modbus_fail_is_temporary_local).
    set_fail(fail, fail_kind(modbus_fail_is_temporary_local(MODBUS_LOCAL_NOT_INITIALISED)));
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
  // A NULL request or a tag that is not Modbus is a caller bug: final.
  set_fail(fail, fail_kind(modbus_fail_is_temporary_local(MODBUS_LOCAL_BAD_REQUEST)));
  if(request == NULL || request->tag == NULL) {
    LOG_ERROR(MODULE, "Invalid params");
    return SYS_ERR_INVALID_PARAM;
  }
  if(request->tag->source != TAG_SOURCE_MODBUS) {
    LOG_ERROR(MODULE, "Invalid tag source");
    return SYS_ERR_INVALID_PARAM;
  }

  // Read token = tag ID (ISS-009, modbus_token.h). config_parse_tags skips
  // tag IDs above TAG_ID_MAX, so this refusal is a caller bug: final.
  uint32_t token = 0;
  if(!modbus_token_encode(request->tag->tagId, false, &token)){
    LOG_ERROR(MODULE, "Tag ID %lu of tag %s above %lu, read not sent",
              (unsigned long)request->tag->tagId, request->tag->name, (unsigned long)TAG_ID_MAX);
    return SYS_ERR_INVALID_PARAM;
  }

  const tag_modbus_config_t* cfg = &request->tag->sourceConfig.modbus;

  // A read must use a read code: addRequest(fc 06, address, quantity) would
  // write `quantity` into the register on every scan. Refused before the
  // lock; logged rate-limited because acquisition asks again every scan.
  // Refused by configuration: final.
  set_fail(fail, fail_kind(modbus_fail_is_temporary_local(MODBUS_LOCAL_READ_REFUSED)));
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
  // A read that does not reach the eModbus queue below gives back the probe
  // it may carry (ISS-010): a local failure says nothing about the slave.
  Error err;
  sys_status_t lockSt = modbus_lock();  // SYS_ERR_TIMEOUT is logged there (rate-limited)
  if(lockSt != SYS_OK){
    probe_give_back(request->tag);
    // A busy mutex passes (temporary); INVALID_STATE (not initialised) cannot
    // happen after the check above, but would be final. Here and below: final
    // for a tag of an untracked slave (fail_for_tag).
    set_fail(fail, fail_for_tag(request->tag, modbus_fail_is_temporary_local(
                       lockSt == SYS_ERR_TIMEOUT ? MODBUS_LOCAL_LOCK_TIMEOUT
                                                 : MODBUS_LOCAL_NOT_INITIALISED)));
    return lockSt;
  }
  err = modbus.addRequest(token, cfg->slaveId, cfg->functionCode, cfg->address, cfg->quantity);
  if(modbus_unlock() != SYS_OK){
    LOG_ERROR(MODULE, "Unlock failed after read of tag %s", request->tag->name);  // not expected
    if(err != SUCCESS) probe_give_back(request->tag);
    // Queued: its own reply decides (temporary). Refused: by its error code.
    set_fail(fail, fail_for_tag(request->tag,
                                err == SUCCESS
                                    ? modbus_fail_is_temporary_local(MODBUS_LOCAL_UNLOCK_FAILED)
                                    : modbus_fail_is_temporary_error((uint8_t)err)));
    return SYS_ERR_FAIL;
  }

  if(err != SUCCESS){
    probe_give_back(request->tag);
    // REQUEST_QUEUE_FULL passes (temporary); a request eModbus refuses for
    // good (slave id, quantity, function code) is final.
    set_fail(fail, fail_for_tag(request->tag, modbus_fail_is_temporary_error((uint8_t)err)));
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
  set_fail(fail, PROTOCOL_FAIL_FINAL);  // queued: unused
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

  // Write token = tag ID | MODBUS_TOKEN_WRITE_BIT (ISS-009): its reply is
  // only logged by the callbacks, never taken as a read result.
  uint32_t token = 0;
  if(!modbus_token_encode(request->tag->tagId, true, &token)){
    LOG_ERROR(MODULE, "Write refused for tag %s: tag ID %lu above %lu", request->tag->name,
              (unsigned long)request->tag->tagId, (unsigned long)TAG_ID_MAX);
    return SYS_ERR_INVALID_PARAM;
  }

  const uint8_t fc = cfg->functionCode;
  Error err;
  if(fc == 0x05 || fc == 0x06 || fc == 0x10){
    sys_status_t lockSt = modbus_lock();  // SYS_ERR_TIMEOUT is logged there
    if(lockSt != SYS_OK) return lockSt;
    // The value for the result line (modbus_write_log.h), recorded under the
    // Modbus mutex so the record order is the queue order; taken back if
    // eModbus refuses the request (no reply will come for it).
    portENTER_CRITICAL(&gWriteLogMux);
    modbus_write_values_sent(&gWriteValues, request->tag->tagId, request->tag->dataType,
                             &request->value);
    portEXIT_CRITICAL(&gWriteLogMux);
    if(fc == 0x06){
      err = modbus.addRequest(token, cfg->slaveId, 0x06, cfg->address, regs[0]);
    }
    else if(fc == 0x10){
      err = modbus.addRequest(token, cfg->slaveId, 0x10, cfg->address, cfg->quantity, cfg->quantity * 2, regs);
    }
    else {
      uint16_t coilValue = request->value.bv ? 0xFF00 : 0x0000;
      err = modbus.addRequest(token, cfg->slaveId, 0x05, cfg->address, coilValue);
    }
    if(err != SUCCESS){
      portENTER_CRITICAL(&gWriteLogMux);
      modbus_write_values_unsent(&gWriteValues);
      portEXIT_CRITICAL(&gWriteLogMux);
    }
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