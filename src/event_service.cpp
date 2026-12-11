#include "event_service.h"
#include "logger.h"

#define MODULE "EVENT"

#ifdef GATEWAY_FAULT_INJECTION
/* `fault drop-event <name>` (ISS-040 hardware test): event_post() drops the
 * next post of an armed link event as a full queue would. Not in the normal
 * firmware. */
#include "system_events.h"
#include "system_fault_drop.h"

static_assert(SYSTEM_FAULT_DROP_ID_NETWORK_UP == APP_EVENT_NETWORK_UP &&
                  SYSTEM_FAULT_DROP_ID_NETWORK_DOWN == APP_EVENT_NETWORK_DOWN &&
                  SYSTEM_FAULT_DROP_ID_MQTT_CONNECTED == APP_EVENT_MQTT_CONNECTED &&
                  SYSTEM_FAULT_DROP_ID_MQTT_DISCONNECTED == APP_EVENT_MQTT_DISCONNECTED,
              "system_fault_drop.h ids out of sync with system_events.h");
#endif

static bool gInitialized = false;
static const int eventPostTicksPeriod = 500;

sys_status_t event_init(){
  if (gInitialized){
    LOG_ERROR(MODULE, "Invalid state");
    return SYS_ERR_INVALID_STATE;
  }

  LOG_INFO(MODULE, "Intializing...");
  esp_err_t err = esp_event_loop_create_default();
  if (err != ESP_OK && err != ESP_ERR_INVALID_STATE){
    LOG_ERROR(MODULE, "Failed to create default loop (%s)", esp_err_to_name(err));
    return SYS_ERR_FAIL;
  }

  gInitialized = true;
  LOG_INFO(MODULE,"Initialize success");

  return SYS_OK;
}

sys_status_t event_register(esp_event_base_t eventBase, int32_t eventId, esp_event_handler_t handler, void* handlerArg){
  if (!gInitialized){
    return SYS_ERR_INVALID_STATE;
  }
  
  esp_err_t err = esp_event_handler_register(eventBase, eventId, handler, handlerArg);
  if (err != ESP_OK){
    LOG_ERROR(MODULE, "Handler register failed (%s)", esp_err_to_name(err));
    return SYS_ERR_FAIL;
  }

  return SYS_OK;
}

sys_status_t event_unregister(esp_event_base_t eventBase, int32_t eventId, esp_event_handler_t handler){
  if (!gInitialized){
    return SYS_ERR_INVALID_STATE;
  }

  esp_err_t err = esp_event_handler_unregister(eventBase, eventId, handler);
  if (err != ESP_OK){
    LOG_ERROR(MODULE, "Handler unregister failed (%s)", esp_err_to_name(err));
    return SYS_ERR_FAIL;
  }

  return SYS_OK;
}

sys_status_t event_post(esp_event_base_t eventBase, int32_t eventId, void* eventData, size_t eventDataSize){
  if (!gInitialized){
    return SYS_ERR_INVALID_STATE;
  }

#ifdef GATEWAY_FAULT_INJECTION
  if (eventBase == APP_EVENTS && system_fault_drop_take(eventId)){
    LOG_WARN(MODULE, "fault: dropped %s (event %ld), not posted, as if the queue were full",
             system_fault_drop_name(eventId), (long)eventId);
    return SYS_ERR_FAIL;
  }
#endif

  esp_err_t err = esp_event_post(eventBase, eventId, eventData, eventDataSize, pdMS_TO_TICKS(eventPostTicksPeriod));
  if (err != ESP_OK){
    LOG_ERROR(MODULE, "Failed to post event (%s)", esp_err_to_name(err));
    return SYS_ERR_FAIL;
  }

  return SYS_OK;
}