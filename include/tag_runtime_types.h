#ifndef TAG_RUNTIME_TYPES_H
#define TAG_RUNTIME_TYPES_H

/**
 * @file tag_runtime_types.h
 * @brief The runtime value of one tag, without the store's API (ISS-048).
 *
 * No Arduino / FreeRTOS dependencies, so the pure acquisition helpers
 * (acquisition_result.h, acquisition_sched.h) work on the real struct and are
 * host-tested. The store itself (lock, lookup) is tag_runtime.h.
 */

#include <stdbool.h>
#include <stdint.h>
#include "tag_types.h"

// Renamed from tag_data_t to tag_runtime_t
typedef struct {
  const tag_config_t* config;
  tag_value_t value;
  uint32_t timestamp;  /* millis() of the last good read (the age reference) */
  bool valid;
  bool changed;
} tag_runtime_t;

#endif
