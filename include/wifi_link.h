#ifndef WIFI_LINK_H
#define WIFI_LINK_H

/**
 * @file wifi_link.h
 * @brief Host-testable published station state, "network up" level and
 * GOT_IP generation (ISS-040).
 *
 * No Arduino / FreeRTOS dependencies. wifi_service.cpp keeps one wifi_link_t
 * and calls wifi_link_publish() inside its gWifiStateMux critical section
 * after every wifi_fsm_step(), BEFORE it applies the step's actions (posts
 * APP_EVENT_NETWORK_DOWN / _UP). Readers of wifi_get_link() therefore see the
 * level even when the event is lost (event_post fails on a full default loop
 * queue); the event only wakes them.
 *
 * - state: the FSM state after the last step (wifi_get_connection_state()).
 * - up: NETWORK_UP was announced and not yet matched by NETWORK_DOWN. It
 *   follows the announcements (WIFI_ACT_POST_UP / _POST_DOWN), not the state,
 *   so the level and the counter always match what was posted. The FSM keeps
 *   upAnnounced == (state == GOT_IP) (wifi_fsm.h), so up == (state == GOT_IP)
 *   too; they could differ only after corrupted FSM memory, and the FSM's
 *   recovery then posts the owed DOWN, which clears up.
 * - gotIpCount: +1 per announced NETWORK_UP (entering GOT_IP), never reset
 *   during a boot (not by wifi_link_reset either); uint32 arithmetic, wraps
 *   after 2^32 links (compare with !=).
 */

#include <stdbool.h>
#include <stdint.h>

#include "wifi_fsm.h"

typedef struct {
  connection_state_t state;
  bool up;
  uint32_t gotIpCount;
} wifi_link_t;

/* IDLE, not up, no link yet (valid as a static initialiser). */
#define WIFI_LINK_INIT { WIFI_CONNECTION_STATE_IDLE, false, 0u }

/**
 * Publish one FSM step: newState is the FSM state after the step, actions its
 * WIFI_ACT_* bits. POST_DOWN clears up; POST_UP sets up and increments
 * gotIpCount (in that order, as the adapter applies them; the FSM never
 * outputs both). Other bits are ignored. NULL link: nothing.
 */
void wifi_link_publish(wifi_link_t* link, connection_state_t newState, uint8_t actions);

/**
 * wifi_start() reset the FSM (wifi_fsm_init): state IDLE, up false, the
 * counter is kept. Returns true if up was still set (a NETWORK_UP without its
 * DOWN; cannot happen while every task exit runs the STOP step), false
 * otherwise or for a NULL link.
 */
bool wifi_link_reset(wifi_link_t* link);

#endif
