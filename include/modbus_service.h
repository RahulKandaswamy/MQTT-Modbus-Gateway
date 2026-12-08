#ifndef MODBUS_SERVICE_H
#define MODBUS_SERVICE_H

#include "system_err.h"
#include "protocol_dispatcher.h"
#include "modbus_health.h"  /* modbus_poll_t and the per-slave rules (ISS-010) */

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
 * (modbus_liveness.h; 14362 ms at 9600 baud, timeout 2000). Logs one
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

/* ------------------------------------------------------------ slave health
 * Per-slave health (ISS-010; rules and constants in modbus_health.h). Every
 * reply, exception and error of a request (read or write) counts for or
 * against the tag's slave; requests that never reached the bus do not count.
 * Tracked: the slaves of tags that are read (modbus_health_tag_tracked),
 * found in the tag registry by modbus_init(); up to MODBUS_HEALTH_MAX_SLAVES,
 * others are always POLL. Before modbus_init() (or if it failed) every slave
 * is POLL / not down. modbus_poll_decision, modbus_slave_is_down and
 * modbus_slave_generation: any task, not from an ISR; one spinlock for
 * microseconds, no blocking, no logging. modbus_post_bus_event: see there. */

/* What to do with one read of `tag` at nowMs (millis()):
 *   MODBUS_POLL  send it (slave UP, not tracked, not a Modbus tag, NULL);
 *   MODBUS_PROBE the slave is DOWN and its probe is due: send this one read.
 *                Consumes the probe: other reads of the slave get SKIP until
 *                the next period (10 s, doubled per probe, max 5 min);
 *   MODBUS_SKIP  the slave is DOWN, no probe due: do not send; the tag's
 *                value is invalid (no reply will come for it).
 * Call once per read actually considered for sending: a PROBE that is then
 * not sent (dispatcher queue full) is lost until the next period. */
modbus_poll_t modbus_poll_decision(const tag_config_t* tag, uint32_t nowMs);

/* True if slaveId is tracked and DOWN. */
bool modbus_slave_is_down(uint8_t slaveId);

/* Changes (+1, wrapping) on every UP/DOWN transition of any slave: compare
 * with a saved value to notice changes cheaply. */
uint32_t modbus_slave_generation(void);

/* Bus-level event (ISS-010): posts APP_EVENT_MODBUS_NETWORK_DOWN when every
 * tracked slave is DOWN (cable, adapter or baud rate, not one dead slave),
 * and APP_EVENT_MODBUS_NETWORK_UP when a slave answers again after that.
 * Level-triggered: the state is compared with the last level posted; at most
 * one post per call; a failed post is retried after
 * MODBUS_BUS_EVENT_RETRY_MS. Nothing is posted at boot while the bus is up.
 * Returns true if it tried to post (it may then have blocked up to
 * MODBUS_BUS_EVENT_MAX_MS), false otherwise (microseconds).
 * Call from the protocol dispatcher task only (its state is not locked), at
 * least every few seconds. Not from a callback, an ISR or a critical section. */
bool modbus_post_bus_event(void);

/* event_post() waits this long when the event loop queue is full; mirrors
 * eventPostTicksPeriod (500 ms, private to src/event_service.cpp): keep them
 * equal until that wait is exported. */
#define MODBUS_BUS_EVENT_POST_WAIT_MS 500u
/* Longest modbus_post_bus_event(): the post wait plus two log lines (the
 * event service's failure line and ours), each a logger mutex wait plus one
 * blocked HWCDC write (2 x LOGGER_LOCK_TIMEOUT_MS, checked in
 * modbus_service.cpp). */
#define MODBUS_BUS_EVENT_LOG_LINE_MS 200u
#define MODBUS_BUS_EVENT_MAX_MS (MODBUS_BUS_EVENT_POST_WAIT_MS + 2u * MODBUS_BUS_EVENT_LOG_LINE_MS)
/* Wait after a failed bus event post before the next try. */
#define MODBUS_BUS_EVENT_RETRY_MS 5000u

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