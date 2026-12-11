#ifndef SYSTEM_SUPERVISOR_H
#define SYSTEM_SUPERVISOR_H

/**
 * @file system_supervisor.h
 * @brief Service supervisor task: the only runtime caller of mqtt, publisher
 *        and subscriber start/stop (ISS-006, ADR 0010).
 *
 * app_event_handler (default event loop task, must not block) calls
 * system_supervisor_notify() for NETWORK_UP/DOWN and MQTT_CONNECTED/
 * DISCONNECTED. That only gives a binary semaphore; it never blocks, never
 * allocates, never logs, and does nothing before the supervisor is started.
 * The supervisor task wakes on that semaphore or every SUPERVISOR_TICK_MS,
 * reads the facts from wifi_get_link() and mqtt_get_link() once per pass
 * (ISS-040) and reconciles the services with them; rules in
 * include/system_supervisor_plan.h. The events only shorten the wait: a lost
 * event costs at most one tick. Blocking stops (mqtt up to 23 s) happen on
 * this task only.
 *
 * Boot: system_supervisor_start() is the "supervisor start" boot step (FIELD
 * group). Because the facts are level-triggered and read from the modules'
 * getters, the order against "wifi start" does not matter for correctness; it
 * runs before it so the first NETWORK_UP is handled without a tick delay.
 */

#include <stdint.h>

#include "system_err.h"

/* Periodic pass without a wake-up: retries pending stops, ends start backoffs,
 * and covers a lost wake-up or a lost event (ISS-040). */
#define SUPERVISOR_TICK_MS 1000u

/* Initialise (once) and start the supervisor task (4096 B, priority 5, core 1).
 * SYS_ERR_INVALID_STATE if already started, SYS_ERR_NO_MEMORY if the task
 * cannot be created. Not stopped at runtime. */
sys_status_t system_supervisor_start(void);

/* Wake the supervisor for an APP_EVENTS id (system_events.h): NETWORK_UP/DOWN
 * and MQTT_CONNECTED/DISCONNECTED; other ids are ignored. Records nothing (the
 * pass reads the getters). Never blocks: safe from the default event loop
 * task. Not from an ISR. */
void system_supervisor_notify(int32_t eventId);

#endif
