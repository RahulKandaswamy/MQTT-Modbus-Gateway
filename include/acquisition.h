#ifndef ACQUISITION_H
#define ACQUISITION_H


#include <Arduino.h>
#include "system_err.h"
#include "protocol_dispatcher.h"

typedef struct {
  uint32_t scanIntervalMs;
  /* Modbus response timeout (modbus_config_t.timeoutMs), for the value age
   * limit (ISS-043, acquisition_age.h). 0 = not given: acquisition_init()
   * assumes ACQ_DEFAULT_MODBUS_TIMEOUT_MS and logs a warning. */
  uint16_t modbusTimeoutMs;
} acquisition_config_t;

/* Modbus timeout assumed when acquisition_config_t.modbusTimeoutMs is 0 (the
 * config default of modbus.timeoutMs). */
#define ACQ_DEFAULT_MODBUS_TIMEOUT_MS 2000u

typedef enum {
  ACQ_STATE_DEINITIALIZED = 300,
  ACQ_STATE_INITIALIZED = 301,
  ACQ_STATE_RUNNING = 302,
  ACQ_STATE_STOPPED = 303
} acq_state_t;

sys_status_t acquisition_init(const acquisition_config_t* cfg);
sys_status_t acquisition_start(void);
sys_status_t acquisition_stop(void);
acq_state_t acquisition_get_state(void);

// Public API for protocol services to post responses back to Acquisition Engine
sys_status_t acquisition_post_response(const protocol_response_t* response);

#endif