#include "logger.h"
#include <stdarg.h>

#define MODULE "LOGGER"

static bool gInitialized = false;
static SemaphoreHandle_t gLoggerMutex = NULL;

/* Dropped lines (mutex busy for LOGGER_LOCK_TIMEOUT_MS). Total since boot and
 * the part not yet reported; atomics: written without the mutex. */
static uint32_t gDroppedTotal = 0;
static uint32_t gDroppedUnreported = 0;

static void saturating_inc(uint32_t* v){
  uint32_t cur = __atomic_load_n(v, __ATOMIC_RELAXED);
  while(cur != UINT32_MAX &&
        !__atomic_compare_exchange_n(v, &cur, cur + 1u, true, __ATOMIC_RELAXED, __ATOMIC_RELAXED)){
  }
}

uint32_t logger_dropped_count(void){
  return __atomic_load_n(&gDroppedTotal, __ATOMIC_RELAXED);
}

sys_status_t logger_init(void){
  if(gInitialized){
    Serial.println("[ERROR] [LOGGER] Invalid state");
    return SYS_ERR_INVALID_STATE;
  } 

  Serial.begin(115200);
  // while (!Serial) {}

  Serial.println("[INFO] [LOGGER] Initializing...");
  
  gLoggerMutex = xSemaphoreCreateMutex();
  if (gLoggerMutex == NULL) {
    Serial.println("[ERROR] [LOGGER] logger mutex create unsuccess");
    return SYS_ERR_NO_MEMORY;
  }

  Serial.println("[INFO] [LOGGER] Initialize success");
  gInitialized = true;
  return SYS_OK;
}

void logger_log(log_level_t level, const char* module, const char* format, ...){
  if(!gInitialized){
    Serial.println("[ERROR] [LOGGER] Logger not initialized");
    return;
  }

  // Bounded: drop and count rather than block (logger.h, ISS-005).
  if(xSemaphoreTake(gLoggerMutex, pdMS_TO_TICKS(LOGGER_LOCK_TIMEOUT_MS)) != pdTRUE){
    saturating_inc(&gDroppedTotal);
    saturating_inc(&gDroppedUnreported);
    return;
  }
  uint32_t dropped = __atomic_exchange_n(&gDroppedUnreported, 0u, __ATOMIC_RELAXED);
  if(dropped > 0u){
    Serial.printf("[WARN] [LOGGER] %lu log line(s) dropped (logger busy)\n", (unsigned long)dropped);
  }

  char message[256];
  va_list args;
  va_start(args, format);
  vsnprintf(message, sizeof(message), format, args);
  va_end(args);

  const char* levelStr = "";
  switch(level){
    case LOG_LEVEL_INFO:
      levelStr = "INFO";
      break;

    case LOG_LEVEL_WARN:
      levelStr = "WARN";
      break;

    case LOG_LEVEL_ERROR:
      levelStr = "ERROR";
      break;

    case LOG_LEVEL_DEBUG:
      levelStr = "DEBUG";
      break;

    default:
      levelStr = "UNKNOWN";
      break;
  }
  Serial.printf("[%s] [%s] %s\n", levelStr, module, message);

  xSemaphoreGive(gLoggerMutex);
}