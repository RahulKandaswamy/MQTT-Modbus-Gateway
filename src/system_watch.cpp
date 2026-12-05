#include "system_watch.h"

#include <string.h>

/* Software watchdog registry (ISS-005). Rules: include/system_watch.h.
 * Pure logic, host-tested in test/test_system_watch. */

static_assert(SYSTEM_WATCH_MAX_ENTRIES >= 1u && SYSTEM_WATCH_MAX_ENTRIES <= 255u,
              "slot index must fit the low 8 bits of an id");

static system_watch_id_t make_id(uint32_t slot, uint32_t gen) {
  return (system_watch_id_t)((gen << 8) | (slot + 1u));
}

/* Entry for a live id, or NULL. */
static system_watch_entry_t* find(system_watch_table_t* t, system_watch_id_t id) {
  if (t == NULL || id == SYSTEM_WATCH_ID_NONE) return NULL;
  uint32_t slotPlusOne = id & 0xFFu;
  if (slotPlusOne == 0u || slotPlusOne > SYSTEM_WATCH_MAX_ENTRIES) return NULL;
  system_watch_entry_t* e = &t->e[slotPlusOne - 1u];
  if (!e->active || e->gen != (id >> 8)) return NULL;
  return e;
}

static uint64_t elapsed_of(const system_watch_entry_t* e, uint64_t nowMs) {
  return nowMs > e->lastBeatMs ? nowMs - e->lastBeatMs : 0u;
}

static void fill_report(const system_watch_entry_t* e, uint32_t slot, uint64_t nowMs,
                        system_watch_report_t* out) {
  if (out == NULL) return;
  uint64_t elapsed = elapsed_of(e, nowMs);
  out->id = make_id(slot, e->gen);
  memcpy(out->name, e->name, sizeof(out->name));
  out->budgetMs = e->budgetMs;
  out->elapsedMs = elapsed;
  out->lateMs = elapsed > e->budgetMs ? elapsed - e->budgetMs : 0u;
}

bool system_watch_budget_ok(uint32_t budgetMs) {
  return budgetMs >= SYSTEM_WATCH_MIN_BUDGET_MS && budgetMs <= SYSTEM_WATCH_MAX_BUDGET_MS;
}

void system_watch_init(system_watch_table_t* t) {
  if (t == NULL) return;
  memset(t, 0, sizeof(*t));
}

sys_status_t system_watch_register(system_watch_table_t* t, const char* name, uint32_t budgetMs,
                                   const void* owner, uint64_t nowMs, system_watch_id_t* id) {
  if (id != NULL) *id = SYSTEM_WATCH_ID_NONE;
  if (t == NULL || name == NULL || id == NULL || name[0] == '\0') return SYS_ERR_INVALID_PARAM;
  if (budgetMs == 0u || budgetMs > SYSTEM_WATCH_MAX_BUDGET_MS) return SYS_ERR_INVALID_PARAM;

  for (uint32_t i = 0; i < SYSTEM_WATCH_MAX_ENTRIES; i++) {
    system_watch_entry_t* e = &t->e[i];
    if (e->active) continue;
    uint32_t gen = (e->gen + 1u) & SYSTEM_WATCH_GEN_MASK;
    if (gen == 0u) gen = 1u;
    memset(e->name, 0, sizeof(e->name));
    strncpy(e->name, name, sizeof(e->name) - 1u);
    e->owner = owner;
    e->lastBeatMs = nowMs;
    e->budgetMs = budgetMs;
    e->gen = gen;
    e->warned = false;
    e->active = true;
    *id = make_id(i, gen);
    return SYS_OK;
  }
  return SYS_ERR_NO_MEMORY;
}

sys_status_t system_watch_beat(system_watch_table_t* t, system_watch_id_t id, uint64_t nowMs) {
  if (t == NULL) return SYS_ERR_INVALID_PARAM;
  system_watch_entry_t* e = find(t, id);
  if (e == NULL) return SYS_ERR_NOT_FOUND;
  e->lastBeatMs = nowMs;
  e->warned = false;
  return SYS_OK;
}

uint8_t system_watch_beat_owner(system_watch_table_t* t, const void* owner, uint64_t nowMs) {
  if (t == NULL || owner == NULL) return 0u;
  uint8_t n = 0u;
  for (uint32_t i = 0; i < SYSTEM_WATCH_MAX_ENTRIES; i++) {
    system_watch_entry_t* e = &t->e[i];
    if (!e->active || e->owner != owner) continue;
    e->lastBeatMs = nowMs;
    e->warned = false;
    n++;
  }
  return n;
}

sys_status_t system_watch_unregister(system_watch_table_t* t, system_watch_id_t id) {
  if (t == NULL) return SYS_ERR_INVALID_PARAM;
  system_watch_entry_t* e = find(t, id);
  if (e == NULL) return SYS_ERR_NOT_FOUND;
  e->active = false;
  e->owner = NULL;
  return SYS_OK;
}

uint8_t system_watch_unregister_owner(system_watch_table_t* t, const void* owner) {
  if (t == NULL || owner == NULL) return 0u;
  uint8_t n = 0u;
  for (uint32_t i = 0; i < SYSTEM_WATCH_MAX_ENTRIES; i++) {
    system_watch_entry_t* e = &t->e[i];
    if (!e->active || e->owner != owner) continue;
    e->active = false;
    e->owner = NULL;
    n++;
  }
  return n;
}

bool system_watch_check(const system_watch_table_t* t, uint64_t nowMs, system_watch_report_t* out) {
  if (t == NULL) return false;
  int32_t worst = -1;
  uint64_t worstLate = 0u;
  for (uint32_t i = 0; i < SYSTEM_WATCH_MAX_ENTRIES; i++) {
    const system_watch_entry_t* e = &t->e[i];
    if (!e->active) continue;
    uint64_t elapsed = elapsed_of(e, nowMs);
    if (elapsed <= e->budgetMs) continue;
    uint64_t late = elapsed - e->budgetMs;
    if (worst < 0 || late > worstLate) {  // strict: ties keep the lower slot
      worst = (int32_t)i;
      worstLate = late;
    }
  }
  if (worst < 0) return false;
  fill_report(&t->e[worst], (uint32_t)worst, nowMs, out);
  return true;
}

bool system_watch_take_slow(system_watch_table_t* t, uint64_t nowMs, system_watch_report_t* out) {
  if (t == NULL) return false;
  for (uint32_t i = 0; i < SYSTEM_WATCH_MAX_ENTRIES; i++) {
    system_watch_entry_t* e = &t->e[i];
    if (!e->active || e->warned) continue;
    // elapsed > budget / 2, without rounding: 2 * elapsed > budget.
    uint64_t elapsed = elapsed_of(e, nowMs);
    if (elapsed * 2u <= (uint64_t)e->budgetMs) continue;
    e->warned = true;
    fill_report(e, i, nowMs, out);
    return true;
  }
  return false;
}

uint8_t system_watch_count(const system_watch_table_t* t) {
  if (t == NULL) return 0u;
  uint8_t n = 0u;
  for (uint32_t i = 0; i < SYSTEM_WATCH_MAX_ENTRIES; i++) {
    if (t->e[i].active) n++;
  }
  return n;
}

bool system_watch_find_owner(const system_watch_table_t* t, const void* owner, uint64_t nowMs,
                             system_watch_report_t* out) {
  if (t == NULL || owner == NULL) return false;
  for (uint32_t i = 0; i < SYSTEM_WATCH_MAX_ENTRIES; i++) {
    const system_watch_entry_t* e = &t->e[i];
    if (!e->active || e->owner != owner) continue;
    fill_report(e, i, nowMs, out);
    return true;
  }
  return false;
}

bool system_watch_entry_at(const system_watch_table_t* t, uint8_t slot, uint64_t nowMs,
                           system_watch_report_t* out) {
  if (t == NULL || slot >= SYSTEM_WATCH_MAX_ENTRIES) return false;
  const system_watch_entry_t* e = &t->e[slot];
  if (!e->active) return false;
  fill_report(e, slot, nowMs, out);
  return true;
}
