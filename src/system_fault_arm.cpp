/* Crash-surviving fault switch (ISS-042 hardware test). Rules:
 * include/system_fault_arm.h. Built only in the fault-injection firmware and
 * on the host (native tests, no ARDUINO); in the normal firmware this file is
 * empty. */
#if defined(GATEWAY_FAULT_INJECTION) || !defined(ARDUINO)

#include "system_fault_arm.h"

#include <stddef.h>

static_assert(sizeof(system_fault_arm_word_t) == 8, "arm word layout has padding");

void system_fault_arm_set(system_fault_arm_word_t* w, bool armed){
  if(w == NULL) return;
  w->magic = armed ? SYSTEM_FAULT_ARM_MAGIC : 0u;
  w->inverse = armed ? ~SYSTEM_FAULT_ARM_MAGIC : 0u;
}

bool system_fault_arm_is_set(const system_fault_arm_word_t* w, bool powerReset){
  if(w == NULL || powerReset) return false;
  return w->magic == SYSTEM_FAULT_ARM_MAGIC && w->inverse == ~SYSTEM_FAULT_ARM_MAGIC;
}

#endif // GATEWAY_FAULT_INJECTION || !ARDUINO
