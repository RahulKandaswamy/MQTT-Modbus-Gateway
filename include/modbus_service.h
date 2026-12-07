#ifndef MODBUS_SERVICE_H
#define MODBUS_SERVICE_H

#include "system_err.h"
#include "protocol_dispatcher.h"

typedef struct{
  uint32_t baudrate;
  uint32_t serialConfig;
  uint8_t txPin;
  uint8_t rxPin;
  uint16_t timeoutMs;
} modbus_config_t;

/* modbus_lock() waits at most this long for the mutex (ISS-005). It is held
 * only around one eModbus addRequest() (queues the request, microseconds), so
 * a timeout means the holder hangs: the waiter (the dispatcher task) gives up
 * and keeps beating its own watchdog, and the hung holder is the task its
 * watchdog names. */
#define MODBUS_LOCK_TIMEOUT_MS 1000u
/* Lock timeouts are logged (ERROR) at most once per this interval, with the
 * number left out since the previous line. */
#define MODBUS_LOCK_LOG_INTERVAL_MS 10000u

sys_status_t modbus_init(const modbus_config_t* cfg);
/* Queue a read / write on the bus (asynchronous; the result arrives through
 * acquisition_post_response()). Blocks at most MODBUS_LOCK_TIMEOUT_MS.
 * SYS_ERR_TIMEOUT: lock not free (logged, rate-limited), nothing queued. */
sys_status_t modbus_read_request(const protocol_request_t* request);
sys_status_t modbus_write_request(const protocol_request_t* request);

/* Restarts the gateway if the eModbus worker is hung (ISS-043): requests are
 * pending and no reply of any kind (onData / onError) came for longer than
 * modbus_liveness_limit_ms(timeoutMs, baudrate) = max(3 x timeout + frame
 * time at the baud rate + callback 1.8 s + idle stamp age 3 s, 10 s)
 * (modbus_liveness.h; 11983 ms at 9600 baud, timeout 2000). Logs one
 * ERROR line, then system_restart(SYSTEM_RESTART_HEALTH_WATCHDOG, "modbus")
 * (does not return; counted as a crash, safe mode stops a loop).
 * No-op before modbus_init() succeeded. With nothing pending it records the
 * idle bus as progress, so the first request after a long idle period does
 * not look stuck.
 * Call from the protocol dispatcher task only, at least every few seconds
 * (it is the only task that queues eModbus requests, so "nothing pending"
 * stays true until it adds one). Not from a callback, an ISR or a critical
 * section. Otherwise microseconds: one spinlock, eModbus pendingRequests()
 * (an unlocked std::queue::size(); a read racing the worker's pop may be off
 * once, which at worst delays or advances the idle stamp by one check).
 * Requests that eModbus finishes still count while their callback runs. */
void modbus_check_liveness(void);

/* Take the Modbus mutex; any task, not from an ISR or a critical section.
 * SYS_OK: held, call modbus_unlock() right after the eModbus call (no logging,
 *   no blocking while holding it, firmware-conventions §4).
 * SYS_ERR_TIMEOUT: not taken within MODBUS_LOCK_TIMEOUT_MS (logged,
 *   rate-limited). Do not call eModbus and do not unlock.
 * SYS_ERR_INVALID_STATE: not initialised. */
sys_status_t modbus_lock(void);
/* Release the mutex taken by modbus_lock() in the calling task.
 * SYS_ERR_INVALID_STATE (nothing released): not initialised, or the caller
 * does not hold the mutex (e.g. after a failed lock). */
sys_status_t modbus_unlock(void);

#endif