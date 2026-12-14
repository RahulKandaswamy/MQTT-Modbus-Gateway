#ifndef SYSTEM_FAULT_ARM_H
#define SYSTEM_FAULT_ARM_H

/**
 * @file system_fault_arm.h
 * @brief A fault-injection switch that survives crash resets but not a power
 *        cycle (ISS-042 hardware test, fault-injection build only).
 *
 * `fault crash-config on|off` (src/system_fault_inject.cpp) arms / disarms
 * "the config module panics just before it reads the configuration files".
 * The test needs the arm to survive the crash resets it causes (panic, then
 * safe mode, then the defaults boot, ADR 0022), so the word lives in
 * RTC_NOINIT memory, which keeps its content over every reset except a power
 * loss. Garbage after power-on reads as "off" (magic + bitwise inverse: a
 * random match needs 64 matching bits), and a boot whose reset class is
 * POWER or BROWNOUT always reads "off" (and the caller clears the word), so a
 * power cycle disarms it for sure. Only `fault crash-config off` and a power
 * cycle disarm it: a planned restart (portal save, "Restart normally", the
 * hourly retry) keeps it, so the tester decides whether the saved
 * configuration is "repaired" (off before saving) or "still crashing" (left
 * armed).
 *
 * Pure (no Arduino / FreeRTOS); built in the fault-injection firmware and on
 * the host only (src/system_fault_arm.cpp is empty in the normal firmware).
 */

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SYSTEM_FAULT_ARM_MAGIC 0x43524346u /* "FCRC": fault crash-config */

/* RTC_NOINIT layout: 8 bytes, no padding. */
typedef struct {
  uint32_t magic;   /* SYSTEM_FAULT_ARM_MAGIC when armed, 0 when off */
  uint32_t inverse; /* ~magic when armed, 0 when off */
} system_fault_arm_word_t;

/* Writes the armed / off pattern into *w. No-op if w is NULL. */
void system_fault_arm_set(system_fault_arm_word_t* w, bool armed);

/* True only for the exact armed pattern and when this boot did not start
 * from a power cycle (powerReset false: reset class not POWER / BROWNOUT).
 * NULL: false. */
bool system_fault_arm_is_set(const system_fault_arm_word_t* w, bool powerReset);

#ifdef __cplusplus
}
#endif

#endif
