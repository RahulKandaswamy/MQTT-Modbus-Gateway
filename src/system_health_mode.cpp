#include "system_health.h"

/* Boot mode flag for other modules (ISS-042, ADR 0022); rules in
 * include/system_health.h. Pure (no Arduino / FreeRTOS), so the getter is
 * host-tested in test/test_system_health_mode. One writer (setup(), "health
 * record" step), readers on any task: a published flag and the value, both
 * changed only with __atomic builtins (release / acquire). */

static bool gPublished = false;
static bool gConfigDefaults = false;

void system_health_mode_publish(bool configDefaults){
  // First call wins: the mode of a boot never changes.
  bool expected = false;
  if(__atomic_load_n(&gPublished, __ATOMIC_ACQUIRE)) return;
  __atomic_store_n(&gConfigDefaults, configDefaults, __ATOMIC_RELAXED);
  __atomic_compare_exchange_n(&gPublished, &expected, true, false, __ATOMIC_RELEASE, __ATOMIC_RELAXED);
}

bool system_health_defaults_boot(void){
  if(!__atomic_load_n(&gPublished, __ATOMIC_ACQUIRE)) return false;
  return __atomic_load_n(&gConfigDefaults, __ATOMIC_RELAXED);
}
