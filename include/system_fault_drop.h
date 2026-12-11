#ifndef SYSTEM_FAULT_DROP_H
#define SYSTEM_FAULT_DROP_H

/**
 * @file system_fault_drop.h
 * @brief One-shot "drop the next post of this link event" switch for the
 *        ISS-040 hardware test (fault-injection build only).
 *
 * `fault drop-event <name>` (src/system_fault_inject.cpp) arms a drop;
 * event_post() (src/event_service.cpp) consumes it on the next post of that
 * event id and returns SYS_ERR_FAIL without posting, exactly like a full
 * default event loop queue. The posting module then logs its "post failed,
 * supervisor polls the link (ISS-040)" warning and the supervisor must still
 * act within SUPERVISOR_TICK_MS from its getters.
 *
 * Pure (no Arduino / FreeRTOS): the armed set is one 32-bit word changed with
 * __atomic builtins, so arming (console task) and taking (esp-mqtt task, wifi
 * task, any poster) need no lock. src/system_fault_drop.cpp compiles to nothing
 * in the normal firmware (it is built only with GATEWAY_FAULT_INJECTION, or on
 * the host for the native tests); event_service.cpp calls it only under
 * GATEWAY_FAULT_INJECTION.
 *
 * Names (command argument):
 *   network-up, network-down, mqtt-connected, mqtt-disconnected  one event
 *   all-link                                                     all four
 *   none                                                         (mask 0) disarm all
 */

#include <stdbool.h>
#include <stdint.h>

#include "system_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The APP_EVENT_* ids this switch knows (include/system_events.h needs
 * esp_event.h, so they are repeated here; event_service.cpp static_asserts
 * that they match). */
#define SYSTEM_FAULT_DROP_ID_NETWORK_UP 400
#define SYSTEM_FAULT_DROP_ID_NETWORK_DOWN 401
#define SYSTEM_FAULT_DROP_ID_MQTT_CONNECTED 402
#define SYSTEM_FAULT_DROP_ID_MQTT_DISCONNECTED 403

/* Armed-set bit of a droppable event id; 0 for any other id. */
uint32_t system_fault_drop_bit(int32_t eventId);

/* Command name of a droppable event id ("mqtt-connected"); NULL otherwise. */
const char* system_fault_drop_name(int32_t eventId);

/* Parse a command argument (exact, case-sensitive) into a mask of bits.
 * "none" gives mask 0. SYS_ERR_INVALID_PARAM for NULL or an unknown name
 * (*mask unchanged). */
sys_status_t system_fault_drop_parse(const char* name, uint32_t* mask);

/* Arm (OR into the armed set) the drops in mask. Any task. */
void system_fault_drop_arm(uint32_t mask);

/* Disarm everything. Any task. */
void system_fault_drop_disarm_all(void);

/* Current armed set. Any task. */
uint32_t system_fault_drop_armed(void);

/* true, and the drop is disarmed, if a drop is armed for eventId: the caller
 * must not post this event. Each arm drops exactly one post, even when two
 * tasks post the same event at once. Any task, never blocks. */
bool system_fault_drop_take(int32_t eventId);

#ifdef __cplusplus
}
#endif

#endif
