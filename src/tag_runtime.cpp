#include "tag_runtime.h"
#include "tag_runtime_limit.h"
#include "logger.h"
#include <stdlib.h>

#define MODULE "TAG_RUNTIME"

static tag_runtime_t* gTagRuntime = NULL;
static SemaphoreHandle_t gRuntimeMutex = NULL;
static bool gInitialized = false;

/* Rate limit of the lock-timeout log line; written under gLockLogMux. */
static tag_runtime_limit_t gLockLogLimit;
static portMUX_TYPE gLockLogMux = portMUX_INITIALIZER_UNLOCKED;

sys_status_t tag_runtime_init(){
  if(gInitialized){
    LOG_ERROR(MODULE, "Invalid state");
    return SYS_ERR_INVALID_STATE;
  }

  LOG_INFO(MODULE, "Intializing...");

  gRuntimeMutex = xSemaphoreCreateMutex();
  if(gRuntimeMutex == NULL){
    free(gTagRuntime);
    LOG_ERROR(MODULE, "Failed to create mutex");
    return SYS_ERR_NO_MEMORY;
  }

  gInitialized = true;

  if(tag_count() == 0){
    LOG_WARN(MODULE, "No active tags found in registry.");
    return SYS_OK; // Fails startup cleanly
  }

  gTagRuntime = (tag_runtime_t*)calloc(tag_count(), sizeof(tag_runtime_t));
  if(gTagRuntime == NULL){
    vSemaphoreDelete(gRuntimeMutex);
    gRuntimeMutex = NULL;
    gInitialized = false;
    LOG_ERROR(MODULE, "Failed to allocate storage for runtime tags");
    return SYS_ERR_NO_MEMORY;
  }
  
  for(uint16_t i = 0; i < tag_count(); i++){
    gTagRuntime[i].config = tag_get_at(i);
    memset(&gTagRuntime[i].value, 0, sizeof(tag_value_t));
    gTagRuntime[i].valid = false;
    gTagRuntime[i].changed = false;
    gTagRuntime[i].timestamp = 0;
  }

  LOG_INFO(MODULE, "Initialize success, allocated storage for %u runtime tags", tag_count());
  gInitialized = true;
  return SYS_OK;
}

sys_status_t tag_runtime_lock(void){
  if(!gInitialized) return SYS_ERR_INVALID_STATE;
  if(xSemaphoreTake(gRuntimeMutex, pdMS_TO_TICKS(TAG_RUNTIME_LOCK_TIMEOUT_MS)) == pdTRUE){
    return SYS_OK;
  }

  // Not holding the mutex here, so logging is allowed; the limiter is shared
  // by all waiting tasks (spinlock for the few compares only).
  uint32_t now = millis();
  uint32_t suppressed = 0;
  portENTER_CRITICAL(&gLockLogMux);
  bool report = tag_runtime_limit_take(&gLockLogLimit, now, TAG_RUNTIME_LOCK_LOG_INTERVAL_MS,
                                       &suppressed);
  portEXIT_CRITICAL(&gLockLogMux);
  if(report){
    LOG_ERROR(MODULE, "Lock not free after %lu ms, skipped (%lu more since last report)",
              (unsigned long)TAG_RUNTIME_LOCK_TIMEOUT_MS, (unsigned long)suppressed);
  }
  return SYS_ERR_TIMEOUT;
}

sys_status_t tag_runtime_unlock(void){
  if(!gInitialized) return SYS_ERR_INVALID_STATE;
  // Giving a FreeRTOS mutex the caller does not hold trips a configASSERT
  // (priority disinheritance): refuse instead.
  if(xSemaphoreGetMutexHolder(gRuntimeMutex) != xTaskGetCurrentTaskHandle()){
    return SYS_ERR_INVALID_STATE;
  }
  xSemaphoreGive(gRuntimeMutex);
  return SYS_OK;
}

tag_runtime_t* tag_runtime_get(uint32_t tagId){
  if(!gInitialized){
    LOG_ERROR(MODULE, "Tag runtime not initialized");
    return NULL;
  }
  for(uint16_t i = 0; i < tag_count(); i++){
    if(gTagRuntime[i].config->tagId == tagId){
      return &gTagRuntime[i];
    }
  }
  return NULL;
}

bool tag_runtime_index_of(uint32_t tagId, uint16_t* index){
  if(!gInitialized || gTagRuntime == NULL || index == NULL) return false;
  for(uint16_t i = 0; i < tag_count(); i++){
    if(gTagRuntime[i].config != NULL && gTagRuntime[i].config->tagId == tagId){
      *index = i;
      return true;
    }
  }
  return false;
}

tag_runtime_t* tag_runtime_get_at(uint16_t idx){
  if(!gInitialized){
    LOG_ERROR(MODULE, "Tag runtime not initialized");
    return NULL;
  }
  if(idx >= tag_count()){
    LOG_ERROR(MODULE, "Invalid tag position");
    return NULL;
  }
  return &gTagRuntime[idx];
}

void tag_runtime_print(const tag_runtime_t* tag){
  if(tag == NULL) return;
  if(tag->config == NULL) return;

  if(!tag->valid){
    LOG_WARN(MODULE, "[%s] INVALID", tag->config->name);
    return;
  }

  switch(tag->config->dataType){
    case TAG_BOOL:{
      LOG_INFO(MODULE, "[%s] = %s", tag->config->name, tag->value.bv ? "TRUE" : "FALSE");
      break;
    }
    case TAG_UINT16:{
      LOG_INFO(MODULE, "[%s] = %u %s", tag->config->name, tag->value.u16v, tag->config->unit);
      break;
    }
    case TAG_INT16:{
      LOG_INFO(MODULE, "[%s] = %d %s", tag->config->name, tag->value.i16v, tag->config->unit);
      break;
    }
    case TAG_UINT32:{
      LOG_INFO(MODULE, "[%s] = %lu %s", tag->config->name, tag->value.u32v, tag->config->unit);
      break;
    }
    case TAG_INT32:{
      LOG_INFO(MODULE, "[%s] = %ld %s", tag->config->name, tag->value.i32v, tag->config->unit);
      break;
    }
    case TAG_FLOAT32:{
      LOG_INFO(MODULE, "[%s] = %.2f %s", tag->config->name, tag->value.f32v, tag->config->unit);
      break;
    }
    case TAG_STRING:{
      LOG_INFO(MODULE, "[%s] = %s", tag->config->name, tag->value.strv);
        break;
      } 
    default:{
      LOG_WARN(MODULE, "[%s] Unknown datatype", tag->config->name);
      break;
    }
  }
}