#ifndef MQTT_LINK_H
#define MQTT_LINK_H

/**
 * @file mqtt_link.h
 * @brief Host-testable "broker connected" level + connect generation (ISS-040).
 *
 * No Arduino / FreeRTOS dependencies. mqtt_service.cpp keeps one mqtt_link_t
 * and calls these transitions inside its gAnnounceMux critical section,
 * BEFORE it posts APP_EVENT_MQTT_CONNECTED / _DISCONNECTED. Readers of
 * mqtt_get_link() therefore see the state even when the event is lost
 * (event_post fails on a full default loop queue); the event only wakes them.
 *
 * - connected: a CONNECTED was announced and not yet matched by a DISCONNECTED.
 * - connectCount: +1 per announced connection (false -> true), never reset;
 *   uint32 arithmetic, wraps after 2^32 connections (compare with !=).
 */

#include <stdint.h>
#include <stdbool.h>

typedef struct {
  bool connected;
  uint32_t connectCount;
} mqtt_link_t;

/* Zero state: not connected, no connection yet (same as a static zero init). */
#define MQTT_LINK_INIT { false, 0u }

/**
 * Broker connection accepted. Sets connected and increments connectCount when
 * it was not connected. Returns true if this is a new announcement (the caller
 * posts APP_EVENT_MQTT_CONNECTED), false for a duplicate or a NULL link.
 */
bool mqtt_link_on_connected(mqtt_link_t *link);

/**
 * Broker connection lost or the client stopped. Clears connected; the counter
 * is kept. Returns true if it was connected (the caller posts
 * APP_EVENT_MQTT_DISCONNECTED), false otherwise or for a NULL link.
 */
bool mqtt_link_on_disconnected(mqtt_link_t *link);

#endif
