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
/* Queue a read / write on the bus (asynchronous). A read's result arrives
 * through acquisition_post_response() (failures with their kind, ISS-048).
 * A write's result (echo, exception, timeout) is only logged by
 * modbus_service and never posted to acquisition: its eModbus token carries
 * MODBUS_TOKEN_WRITE_BIT (ISS-009, modbus_token.h).
 * Blocks at most MODBUS_LOCK_TIMEOUT_MS.
 * SYS_ERR_TIMEOUT: lock not free (logged, rate-limited), nothing queued.
 * modbus_read_request: on any failure *fail (if not NULL) gets the kind of
 * the failure for the tag's value (modbus_health.h "fail kind", local causes
 * and addRequest errors): PROTOCOL_FAIL_TEMPORARY for a lock timeout or a
 * full eModbus queue (only if the tag's slave is tracked), PROTOCOL_FAIL_FINAL
 * for not initialised, a bad or refused request, and any failure of a tag
 * whose slave is not tracked; on SYS_OK it gets PROTOCOL_FAIL_FINAL (unused). */
sys_status_t modbus_read_request(const protocol_request_t* request, protocol_fail_t* fail);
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
 * against the tag's slave; requests that never reached the bus, and replies
 * from another slave (SERVER_ID_MISMATCH), do not count.
 * Tracked: the slaves of tags that are read (modbus_health_tag_tracked),
 * found in the tag registry by modbus_init(); up to MODBUS_HEALTH_MAX_SLAVES,
 * others are always POLL, never go DOWN, and every failed read of their tags
 * is reported FINAL (ISS-048). Before modbus_init() (or if it failed) every
 * slave is POLL / not down. modbus_poll_decision, modbus_probe_cancel,
 * modbus_slave_is_down, modbus_take_went_down and modbus_slave_generation:
 * any task, not from an ISR; spinlocked for microseconds, no blocking, no
 * logging.
 * modbus_report_health: see there. */

/* What to do with one read of `tag` at nowMs (millis()):
 *   MODBUS_POLL  send it (slave UP or not tracked; always for a tag that is
 *                not tracked: not Modbus, write-only, a read refused before
 *                the bus (STRING, write fc, numeric from coils), NULL; such
 *                a tag never takes a probe);
 *   MODBUS_PROBE the slave is DOWN and its probe is due, and this tag is
 *                next in the slave's probe rotation (its tracked tags in
 *                registry order; any of them once the probe has been due
 *                for MODBUS_SLAVE_PROBE_GRACE_MS): send this one read. It
 *                consumes the probe: other reads of the slave get SKIP until
 *                the next period (10 s, doubled per probe, max 5 min);
 *   MODBUS_SKIP  the slave is DOWN, no probe for this tag: do not send; the
 *                tag's value is invalid (no reply will come for it).
 * Call once per read actually considered for sending. If a PROBE read is
 * then not sent, call modbus_probe_cancel(tag). O(1), or O(tags) while a
 * probe is due (the registry is scanned outside the spinlock). */
modbus_poll_t modbus_poll_decision(const tag_config_t* tag, uint32_t nowMs);

/* Gives back the probe `tag` got from modbus_poll_decision() when its read
 * never reached the bus (e.g. protocol_dispatcher_post() failed): the probe
 * is due again at once, same period, same tag first. No-op if the tag holds
 * no outstanding probe (or the slave is UP again). modbus_read_request()
 * already does this for its own local failures (Modbus lock timeout, eModbus
 * refused the request). */
void modbus_probe_cancel(const tag_config_t* tag);

/* True if slaveId is tracked and DOWN. */
bool modbus_slave_is_down(uint8_t slaveId);

/* Slaves that went DOWN since the last call (ISS-048), whatever their state
 * now: a slave that went DOWN and came back UP before the caller looked is
 * still reported, so its held values can be invalidated. ORs their bits
 * into out (slave id: bit id & 7 of byte id >> 3; other bits of out are left
 * as they are) and clears them, atomically (one spinlock, 32 bytes). True if
 * at least one bit was added. NULL out: false, nothing cleared.
 * Every UP -> DOWN transition also changes modbus_slave_generation(), so a
 * caller can keep using the generation to know when to call this.
 * The bits are handed out once: a caller that cannot apply them now (e.g. a
 * tag_runtime lock timeout) must keep them for its next try.
 * Meant for one consumer (the acquisition task); any task, not from an ISR. */
bool modbus_take_went_down(uint8_t out[MODBUS_SLAVE_BITMAP_BYTES]);

/* Changes (+1, wrapping) on every UP/DOWN transition of any slave: compare
 * with a saved value to notice changes cheaply. */
uint32_t modbus_slave_generation(void);

/* Reports slave health, one thing per call (ISS-010):
 *  - the bus-level event (modbus_bus_event_next): APP_EVENT_MODBUS_NETWORK_DOWN
 *    when every tracked slave is DOWN (cable, adapter or baud rate, not one
 *    dead slave), APP_EVENT_MODBUS_NETWORK_UP when a slave answers again after
 *    that; level-triggered, a failed post is retried after
 *    MODBUS_BUS_EVENT_RETRY_MS, nothing is posted at boot while the bus is up;
 *  - otherwise at most one deferred slave line: a slave whose UP/DOWN changes
 *    were left out by the per-slave log limit, with its current state and the
 *    number left out;
 *  - otherwise at most one write summary line (ISS-009, modbus_write_log.h):
 *    a tag whose failed writes were left out by the burst limit and no later
 *    line of that tag reported them.
 * Returns true if it posted or logged (it may then have blocked up to
 * MODBUS_BUS_EVENT_MAX_MS), false otherwise (microseconds).
 * Call from the protocol dispatcher task only (its bus event state is not
 * locked), at least every few seconds. Not from a callback, an ISR or a
 * critical section. */
bool modbus_report_health(void);

/* event_post() waits this long when the event loop queue is full; mirrors
 * eventPostTicksPeriod (500 ms, private to src/event_service.cpp): keep them
 * equal until that wait is exported. */
#define MODBUS_BUS_EVENT_POST_WAIT_MS 500u
/* Longest modbus_report_health(): the post wait plus two log lines (the
 * event service's failure line and ours), each a logger mutex wait plus one
 * blocked HWCDC write (2 x LOGGER_LOCK_TIMEOUT_MS, checked in
 * modbus_service.cpp). A deferred slave line alone is one line. */
#define MODBUS_BUS_EVENT_LOG_LINE_MS 200u
#define MODBUS_BUS_EVENT_MAX_MS (MODBUS_BUS_EVENT_POST_WAIT_MS + 2u * MODBUS_BUS_EVENT_LOG_LINE_MS)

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