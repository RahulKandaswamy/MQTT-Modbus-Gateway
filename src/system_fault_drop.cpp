/* One-shot link-event drop switch (ISS-040 hardware test). Rules:
 * include/system_fault_drop.h. Built only in the fault-injection firmware and
 * on the host (native tests, no ARDUINO); in the normal firmware this file is
 * empty. */
#if defined(GATEWAY_FAULT_INJECTION) || !defined(ARDUINO)

#include "system_fault_drop.h"

#include <string.h>

typedef struct {
  const char* name;
  int32_t eventId;
} drop_entry_t;

static const drop_entry_t kEntries[] = {
    {"network-up", SYSTEM_FAULT_DROP_ID_NETWORK_UP},
    {"network-down", SYSTEM_FAULT_DROP_ID_NETWORK_DOWN},
    {"mqtt-connected", SYSTEM_FAULT_DROP_ID_MQTT_CONNECTED},
    {"mqtt-disconnected", SYSTEM_FAULT_DROP_ID_MQTT_DISCONNECTED},
};
#define DROP_ENTRY_COUNT (sizeof(kEntries) / sizeof(kEntries[0]))

static_assert(DROP_ENTRY_COUNT <= 32u, "one bit per entry in a 32-bit word");

/* Bit i = drop the next post of kEntries[i]. Only changed with __atomic. */
static uint32_t gArmed = 0;

static uint32_t all_bits(void){
  return (uint32_t)((1ull << DROP_ENTRY_COUNT) - 1ull);
}

uint32_t system_fault_drop_bit(int32_t eventId){
  for(size_t i = 0; i < DROP_ENTRY_COUNT; i++){
    if(kEntries[i].eventId == eventId) return 1u << i;
  }
  return 0u;
}

const char* system_fault_drop_name(int32_t eventId){
  for(size_t i = 0; i < DROP_ENTRY_COUNT; i++){
    if(kEntries[i].eventId == eventId) return kEntries[i].name;
  }
  return NULL;
}

sys_status_t system_fault_drop_parse(const char* name, uint32_t* mask){
  if(name == NULL || mask == NULL) return SYS_ERR_INVALID_PARAM;
  if(strcmp(name, "none") == 0){
    *mask = 0u;
    return SYS_OK;
  }
  if(strcmp(name, "all-link") == 0){
    *mask = all_bits();
    return SYS_OK;
  }
  for(size_t i = 0; i < DROP_ENTRY_COUNT; i++){
    if(strcmp(name, kEntries[i].name) == 0){
      *mask = 1u << i;
      return SYS_OK;
    }
  }
  return SYS_ERR_INVALID_PARAM;
}

void system_fault_drop_arm(uint32_t mask){
  __atomic_fetch_or(&gArmed, mask & all_bits(), __ATOMIC_SEQ_CST);
}

void system_fault_drop_disarm_all(void){
  __atomic_store_n(&gArmed, 0u, __ATOMIC_SEQ_CST);
}

uint32_t system_fault_drop_armed(void){
  return __atomic_load_n(&gArmed, __ATOMIC_SEQ_CST);
}

bool system_fault_drop_take(int32_t eventId){
  uint32_t bit = system_fault_drop_bit(eventId);
  if(bit == 0u) return false;
  // Clear the bit and look at the value before: of two tasks racing for the
  // same arm, exactly one sees the bit set.
  uint32_t before = __atomic_fetch_and(&gArmed, ~bit, __ATOMIC_SEQ_CST);
  return (before & bit) != 0u;
}

#endif // GATEWAY_FAULT_INJECTION || !ARDUINO
