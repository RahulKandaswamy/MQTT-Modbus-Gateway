#include "wifi_link.h"

#include <stddef.h>  // NULL

void wifi_link_publish(wifi_link_t* link, connection_state_t newState, uint8_t actions) {
  if (link == NULL) return;
  link->state = newState;
  if (actions & WIFI_ACT_POST_DOWN) {
    link->up = false;
  }
  if (actions & WIFI_ACT_POST_UP) {
    link->up = true;
    link->gotIpCount++;  // unsigned: wraps after 2^32, readers compare with !=
  }
}

bool wifi_link_reset(wifi_link_t* link) {
  if (link == NULL) return false;
  bool was = link->up;
  link->state = WIFI_CONNECTION_STATE_IDLE;
  link->up = false;
  return was;
}
