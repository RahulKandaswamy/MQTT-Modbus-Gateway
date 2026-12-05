#ifndef SYSTEM_WATCH_H
#define SYSTEM_WATCH_H

/**
 * @file system_watch.h
 * @brief Host-testable software watchdog registry (ISS-005).
 *
 * No Arduino / FreeRTOS / ESP-IDF dependencies. The health monitor
 * (system_monitor.h) keeps one table under a spinlock and checks it every
 * second; services do not call this file directly.
 *
 * An entry is a name, a budget and the time of its last beat. It is overdue
 * when now - lastBeat > budget (strictly greater: exactly the budget is still
 * in time). Time is injected as uint64 milliseconds since boot (no wrap).
 *
 * Ids: (generation << 8) | (slot + 1). Every register on a slot increments the
 * slot's 24-bit generation (skipping 0), so an id kept after unregister, or
 * after the slot was reused, no longer matches: beat/unregister with it return
 * SYS_ERR_NOT_FOUND and touch nothing. Id 0 (SYSTEM_WATCH_ID_NONE) is never
 * valid. A stale id could only match again after 2^24 - 1 registrations of
 * the same slot.
 *
 * Owner: an opaque pointer (the FreeRTOS task handle on target), or NULL.
 * Entries with an owner can also be beaten / removed through the owner (a task
 * beats "its own" entries without keeping the id). Entries without an owner
 * are reached only through their id.
 *
 * A zero-initialised table is a valid empty table (static storage needs no
 * init call); system_watch_init() resets one explicitly.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "system_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SYSTEM_WATCH_MAX_ENTRIES 12u
/* Name copy incl. NUL; equal to SYSTEM_HEALTH_DETAIL_LEN, so a watchdog
 * restart note carries the whole name. Longer names are truncated. */
#define SYSTEM_WATCH_NAME_LEN 24u
/* Longest accepted budget (10 min). */
#define SYSTEM_WATCH_MAX_BUDGET_MS 600000u
/* Shortest budget the monitor and system_task accept (the registry itself
 * takes any budget >= 1, so its logic can be tested with small numbers). A
 * waiting task beats once per wait slice (1 s) and the monitor checks once per
 * period (1 s): a beat can look up to slice + period old, plus scheduling
 * jitter. 2 x slice + period = 3 s (static_assert in system_monitor.cpp). */
#define SYSTEM_WATCH_MIN_BUDGET_MS 3000u

#define SYSTEM_WATCH_ID_NONE 0u
#define SYSTEM_WATCH_GEN_MASK 0x00FFFFFFu

typedef uint32_t system_watch_id_t;

typedef struct {
  char name[SYSTEM_WATCH_NAME_LEN];
  const void* owner;   /* NULL: reachable by id only */
  uint64_t lastBeatMs;
  uint32_t budgetMs;
  uint32_t gen;        /* generation of the current / last registration, 24 bits */
  bool active;
  bool warned;         /* half-budget warning given for the current stall */
} system_watch_entry_t;

typedef struct {
  system_watch_entry_t e[SYSTEM_WATCH_MAX_ENTRIES];
} system_watch_table_t;

typedef struct {
  system_watch_id_t id;
  char name[SYSTEM_WATCH_NAME_LEN];
  uint32_t budgetMs;
  uint64_t elapsedMs;  /* now - lastBeat */
  uint64_t lateMs;     /* elapsed - budget for an overdue entry, else 0 */
} system_watch_report_t;

/* True if budgetMs is in [SYSTEM_WATCH_MIN_BUDGET_MS, SYSTEM_WATCH_MAX_BUDGET_MS]:
 * the range the monitor accepts for a real entry. */
bool system_watch_budget_ok(uint32_t budgetMs);

/* Empty table (generations back to 0). No-op if t is NULL. */
void system_watch_init(system_watch_table_t* t);

/* Adds an entry in the lowest free slot, last beat = nowMs.
 * SYS_ERR_INVALID_PARAM: t, name or id NULL, name empty, budget 0 or
 *   > SYSTEM_WATCH_MAX_BUDGET_MS.
 * SYS_ERR_NO_MEMORY: table full.
 * *id is SYSTEM_WATCH_ID_NONE on any error. */
sys_status_t system_watch_register(system_watch_table_t* t, const char* name, uint32_t budgetMs,
                                   const void* owner, uint64_t nowMs, system_watch_id_t* id);

/* Last beat = nowMs, clears the warning. SYS_ERR_NOT_FOUND for a stale,
 * unknown or NONE id; SYS_ERR_INVALID_PARAM if t is NULL. */
sys_status_t system_watch_beat(system_watch_table_t* t, system_watch_id_t id, uint64_t nowMs);

/* Beats every active entry of owner. Returns how many; 0 if owner is NULL. */
uint8_t system_watch_beat_owner(system_watch_table_t* t, const void* owner, uint64_t nowMs);

/* Stops watching. SYS_ERR_NOT_FOUND for a stale, unknown or NONE id. */
sys_status_t system_watch_unregister(system_watch_table_t* t, system_watch_id_t id);

/* Removes every active entry of owner. Returns how many; 0 if owner is NULL. */
uint8_t system_watch_unregister_owner(system_watch_table_t* t, const void* owner);

/* True if an entry is overdue; *out gets the most overdue one (largest
 * lateMs; ties: lowest slot). A last beat later than nowMs (beat raced the
 * caller's clock read) counts as elapsed 0. out may be NULL. */
bool system_watch_check(const system_watch_table_t* t, uint64_t nowMs, system_watch_report_t* out);

/* Half-budget warning: true for the lowest slot whose elapsed time is more
 * than half its budget and that was not reported since its last beat; marks
 * it reported (*out filled, lateMs 0 unless already overdue). Call repeatedly
 * to get all of them; each stall is reported once. out may be NULL. */
bool system_watch_take_slow(system_watch_table_t* t, uint64_t nowMs, system_watch_report_t* out);

/* Number of active entries (0 for NULL). */
uint8_t system_watch_count(const system_watch_table_t* t);

/* Diagnostics (fault-injection console, logs); change nothing. */

/* True if owner (not NULL) has an active entry; *out gets the one in the
 * lowest slot. out may be NULL. */
bool system_watch_find_owner(const system_watch_table_t* t, const void* owner, uint64_t nowMs,
                             system_watch_report_t* out);

/* True if slot (0 .. SYSTEM_WATCH_MAX_ENTRIES - 1) holds an active entry;
 * *out gets it. Out of range or NULL table: false. out may be NULL. */
bool system_watch_entry_at(const system_watch_table_t* t, uint8_t slot, uint64_t nowMs,
                           system_watch_report_t* out);

#ifdef __cplusplus
}
#endif

#endif
