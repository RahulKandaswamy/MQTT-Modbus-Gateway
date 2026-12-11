#include "mqtt_link.h"
#include <stddef.h>  // NULL

bool mqtt_link_on_connected(mqtt_link_t *link){
  if(link == NULL) return false;
  if(link->connected) return false;
  link->connected = true;
  link->connectCount++;  // unsigned: wraps after 2^32, readers compare with !=
  return true;
}

bool mqtt_link_on_disconnected(mqtt_link_t *link){
  if(link == NULL) return false;
  bool was = link->connected;
  link->connected = false;
  return was;
}
