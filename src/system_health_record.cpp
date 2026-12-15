#include "system_health_record.h"

#include <stdio.h>
#include <string.h>

/* Boot record and safe-mode decision; rules in include/system_health_record.h.
 * Pure logic, host-tested in test/test_system_health_record. */

static_assert(sizeof(system_health_note_t) == 40, "note layout has implicit padding");
static_assert(sizeof(system_health_crash_t) == 36, "crash layout has implicit padding");
static_assert(sizeof(system_health_record_t) == 52, "record layout has implicit padding");
static_assert(sizeof(system_health_blob_t) == 64, "blob layout has implicit padding");
static_assert(sizeof(system_health_record_t) <= UINT16_MAX, "size field is 16 bits");
static_assert(SYSTEM_DEFAULTS_BOOT_CRASH_STREAK > SYSTEM_SAFE_MODE_CRASH_STREAK,
              "ADR 0022: the defaults boot comes after safe mode with the files");
static_assert(SYSTEM_HEALTH_NVS_STREAK_CAP >= SYSTEM_DEFAULTS_BOOT_CRASH_STREAK,
              "every threshold must survive a power loss (NVS)");
static_assert(SYSTEM_DEFAULTS_BOOT_CRASH_STREAK <= UINT8_MAX, "crashStreak is 8 bits");

/* ------------------------------------------------------------------ names */

const char* system_reset_reason_name(system_reset_reason_t reason) {
  switch (reason) {
    case SYSTEM_RESET_UNKNOWN:      return "unknown";
    case SYSTEM_RESET_POWERON:      return "power_on";
    case SYSTEM_RESET_EXT:          return "external";
    case SYSTEM_RESET_SW:           return "software";
    case SYSTEM_RESET_PANIC:        return "panic";
    case SYSTEM_RESET_INT_WDT:      return "int_wdt";
    case SYSTEM_RESET_TASK_WDT:     return "task_wdt";
    case SYSTEM_RESET_WDT:          return "wdt";
    case SYSTEM_RESET_DEEPSLEEP:    return "deep_sleep";
    case SYSTEM_RESET_BROWNOUT:     return "brownout";
    case SYSTEM_RESET_SDIO:         return "sdio";
    case SYSTEM_RESET_REASON_COUNT: break;
  }
  return "unknown";
}

const char* system_restart_cause_name(system_restart_cause_t cause) {
  switch (cause) {
    case SYSTEM_RESTART_NONE:             return "none";
    case SYSTEM_RESTART_PLANNED:          return "planned";
    case SYSTEM_RESTART_SAFE_MODE_RETRY:  return "safe_mode_retry";
    case SYSTEM_RESTART_USER_NORMAL_BOOT: return "user_normal_boot";
    case SYSTEM_RESTART_HEALTH_WATCHDOG:  return "health_watchdog";
    case SYSTEM_RESTART_BOOT_OOM:         return "boot_oom";
    case SYSTEM_RESTART_CAUSE_COUNT:      break;
  }
  return "unknown";
}

const char* system_reset_class_name(system_reset_class_t cls) {
  switch (cls) {
    case SYSTEM_RESET_CLASS_OTHER:    return "other";
    case SYSTEM_RESET_CLASS_CRASH:    return "crash";
    case SYSTEM_RESET_CLASS_PLANNED:  return "planned";
    case SYSTEM_RESET_CLASS_POWER:    return "power";
    case SYSTEM_RESET_CLASS_BROWNOUT: return "brownout";
    case SYSTEM_RESET_CLASS_COUNT:    break;
  }
  return "unknown";
}

const char* system_health_source_name(system_health_source_t src) {
  switch (src) {
    case SYSTEM_HEALTH_SRC_FRESH: return "fresh";
    case SYSTEM_HEALTH_SRC_NVS:   return "nvs";
    case SYSTEM_HEALTH_SRC_RTC:   return "rtc";
  }
  return "unknown";
}

/* -------------------------------------------------------------------- CRC */

uint32_t system_health_crc32(const void* data, size_t len) {
  uint32_t crc = 0xFFFFFFFFu;
  const uint8_t* p = (const uint8_t*)data;
  if (p == NULL) len = 0;
  for (size_t i = 0; i < len; i++) {
    crc ^= p[i];
    for (int b = 0; b < 8; b++) {
      crc = (crc & 1u) ? (crc >> 1) ^ 0xEDB88320u : (crc >> 1);
    }
  }
  return crc ^ 0xFFFFFFFFu;
}

/* ---------------------------------------------------------------- helpers */

/* Copies at most dstSize - 1 bytes of src (stops at NUL or srcMax), replacing
 * bytes outside printable ASCII with '?'. dst always NUL-terminated. */
static void copy_printable(char* dst, size_t dstSize, const char* src, size_t srcMax) {
  if (dst == NULL || dstSize == 0) return;
  size_t n = 0;
  while (src != NULL && n + 1 < dstSize && n < srcMax && src[n] != '\0') {
    unsigned char c = (unsigned char)src[n];
    dst[n] = (c >= 0x20 && c <= 0x7E) ? (char)c : '?';
    n++;
  }
  memset(dst + n, 0, dstSize - n); /* zero the tail: deterministic CRC */
}

static bool has_nul(const char* s, size_t len) { return memchr(s, '\0', len) != NULL; }

static uint32_t sat_inc_u32(uint32_t v) { return v == UINT32_MAX ? v : v + 1u; }
static uint8_t sat_inc_u8(uint8_t v) { return v == UINT8_MAX ? v : (uint8_t)(v + 1u); }

/* ------------------------------------------------------------------- note */

void system_health_note_make(system_health_note_t* note, system_restart_cause_t cause,
                             const char* detail, uint32_t uptimeSec) {
  if (note == NULL) return;
  memset(note, 0, sizeof(*note));
  note->magic = SYSTEM_HEALTH_NOTE_MAGIC;
  note->cause = ((unsigned)cause < (unsigned)SYSTEM_RESTART_CAUSE_COUNT) ? (uint8_t)cause
                                                                         : (uint8_t)SYSTEM_RESTART_NONE;
  note->uptimeSec = uptimeSec;
  copy_printable(note->detail, sizeof(note->detail), detail, (size_t)-1);
  note->crc = system_health_crc32(note, offsetof(system_health_note_t, crc));
}

void system_health_note_read(const system_health_note_t* note, system_health_note_info_t* out) {
  if (out == NULL) return;
  memset(out, 0, sizeof(*out));
  out->cause = SYSTEM_RESTART_NONE;
  if (note == NULL) return;
  if (note->magic != SYSTEM_HEALTH_NOTE_MAGIC) return;
  if (note->crc != system_health_crc32(note, offsetof(system_health_note_t, crc))) return;
  if (note->cause >= (uint8_t)SYSTEM_RESTART_CAUSE_COUNT) return;
  if (!has_nul(note->detail, sizeof(note->detail))) return;

  out->valid = true;
  out->cause = (system_restart_cause_t)note->cause;
  out->uptimeSec = note->uptimeSec;
  copy_printable(out->detail, sizeof(out->detail), note->detail, sizeof(note->detail));
}

bool system_health_cause_is_crash(system_restart_cause_t cause) {
  return cause == SYSTEM_RESTART_HEALTH_WATCHDOG || cause == SYSTEM_RESTART_BOOT_OOM;
}

bool system_health_restart_note_replace(bool restarting, system_restart_cause_t current,
                                        system_restart_cause_t incoming) {
  if (!restarting) return true;
  return system_health_cause_is_crash(incoming) && !system_health_cause_is_crash(current);
}

/* ----------------------------------------------------------------- record */

void system_health_blob_encode(const system_health_record_t* rec, system_health_blob_t* out) {
  if (rec == NULL || out == NULL) return;
  system_health_record_t copy = *rec; /* rec may alias out->rec */
  memset(out, 0, sizeof(*out));
  out->magic = SYSTEM_HEALTH_RECORD_MAGIC;
  out->version = SYSTEM_HEALTH_RECORD_VERSION;
  out->size = (uint16_t)sizeof(system_health_record_t);
  out->rec = copy;
  out->crc = system_health_crc32(out, offsetof(system_health_blob_t, crc));
}

bool system_health_blob_decode(const void* data, size_t len, system_health_record_t* out) {
  if (out == NULL) return false;
  memset(out, 0, sizeof(*out));
  if (data == NULL || len != sizeof(system_health_blob_t)) return false;

  system_health_blob_t blob;
  memcpy(&blob, data, sizeof(blob)); /* data may be unaligned */
  if (blob.magic != SYSTEM_HEALTH_RECORD_MAGIC) return false;
  if (blob.version != SYSTEM_HEALTH_RECORD_VERSION) return false;
  if (blob.size != sizeof(system_health_record_t)) return false;
  if (blob.crc != system_health_crc32(&blob, offsetof(system_health_blob_t, crc))) return false;

  *out = blob.rec;
  out->defaultsBoot = (blob.rec.defaultsBoot == 1u) ? 1u : 0u;
  out->lastBootSafe = (blob.rec.lastBootSafe == 1u) ? 1u : 0u;
  memset(out->reserved, 0, sizeof(out->reserved));
  system_health_crash_t* c = &out->lastCrash;
  if (c->resetReason >= (uint8_t)SYSTEM_RESET_REASON_COUNT) c->resetReason = SYSTEM_RESET_UNKNOWN;
  if (c->noteCause >= (uint8_t)SYSTEM_RESTART_CAUSE_COUNT) c->noteCause = SYSTEM_RESTART_NONE;
  memset(c->reserved, 0, sizeof(c->reserved));
  char detail[SYSTEM_HEALTH_DETAIL_LEN];
  copy_printable(detail, sizeof(detail), blob.rec.lastCrash.detail, sizeof(detail));
  memcpy(c->detail, detail, sizeof(c->detail));
  return true;
}

system_health_source_t system_health_record_select(const system_health_record_t* nvs,
                                                   const system_health_record_t* rtc,
                                                   system_health_record_t* out) {
  if (out == NULL) return SYSTEM_HEALTH_SRC_FRESH;
  if (nvs != NULL && (rtc == NULL || nvs->bootCount > rtc->bootCount)) {
    *out = *nvs;
    return SYSTEM_HEALTH_SRC_NVS;
  }
  if (rtc != NULL) {
    *out = *rtc;
    return SYSTEM_HEALTH_SRC_RTC;
  }
  memset(out, 0, sizeof(*out));
  return SYSTEM_HEALTH_SRC_FRESH;
}

/* -------------------------------------------------------- NVS write policy */

static uint8_t capped_streak(uint8_t streak) {
  return streak > SYSTEM_HEALTH_NVS_STREAK_CAP ? (uint8_t)SYSTEM_HEALTH_NVS_STREAK_CAP : streak;
}

bool system_health_nvs_write_needed(system_health_nvs_read_t read,
                                    const system_health_record_t* inNvs,
                                    const system_health_record_t* next) {
  if (next == NULL) return false;
  if (read != SYSTEM_HEALTH_NVS_READ_OK && read != SYSTEM_HEALTH_NVS_READ_NONE) return false;
  if (inNvs == NULL) return true;
  if (capped_streak(next->crashStreak) != capped_streak(inNvs->crashStreak)) return true;
  /* ADR 0022: defaultsBoot / lastBootSafe are never a reason of their own
   * (they ride along with every write; why that suffices: header). */
  if (next->bootCount < inNvs->bootCount) return true; /* NVS ahead: resync */
  return next->bootCount - inNvs->bootCount >= SYSTEM_HEALTH_NVS_MAX_LAG_BOOTS;
}

/* --------------------------------------------------------------- decision */

bool system_health_cause_is_planned(system_restart_cause_t cause) {
  return cause == SYSTEM_RESTART_PLANNED || cause == SYSTEM_RESTART_SAFE_MODE_RETRY ||
         cause == SYSTEM_RESTART_USER_NORMAL_BOOT;
}

bool system_health_restart_recovered(system_reset_reason_t reason,
                                     system_restart_cause_t noteCause) {
  return reason == SYSTEM_RESET_WDT && system_health_cause_is_planned(noteCause);
}

system_reset_class_t system_health_classify(system_reset_reason_t reason,
                                            system_restart_cause_t noteCause) {
  switch (reason) {
    case SYSTEM_RESET_PANIC:
    case SYSTEM_RESET_INT_WDT:
    case SYSTEM_RESET_TASK_WDT:
      /* The app was running when it crashed, also during a restart: a crash
       * whatever the note says. */
      return SYSTEM_RESET_CLASS_CRASH;
    case SYSTEM_RESET_WDT:
      /* ISS-047: the RTC watchdog (our 5 s restart fallback, or IDF's
       * flash-boot watchdog after a failed ROM boot) finished a restart the
       * firmware started for a planned reason: planned. With a crash note, the
       * breadcrumb or no note it is a crash. */
      return system_health_restart_recovered(reason, noteCause) ? SYSTEM_RESET_CLASS_PLANNED
                                                                 : SYSTEM_RESET_CLASS_CRASH;
    case SYSTEM_RESET_POWERON:
    case SYSTEM_RESET_EXT:
      return SYSTEM_RESET_CLASS_POWER;
    case SYSTEM_RESET_BROWNOUT:
      return SYSTEM_RESET_CLASS_BROWNOUT;
    case SYSTEM_RESET_SW:
      switch (noteCause) {
        case SYSTEM_RESTART_HEALTH_WATCHDOG:
        case SYSTEM_RESTART_BOOT_OOM:
          return SYSTEM_RESET_CLASS_CRASH;
        case SYSTEM_RESTART_PLANNED:
        case SYSTEM_RESTART_SAFE_MODE_RETRY:
        case SYSTEM_RESTART_USER_NORMAL_BOOT:
          return SYSTEM_RESET_CLASS_PLANNED;
        case SYSTEM_RESTART_NONE:
        case SYSTEM_RESTART_CAUSE_COUNT:
          break;
      }
      return SYSTEM_RESET_CLASS_OTHER;
    case SYSTEM_RESET_UNKNOWN:
    case SYSTEM_RESET_DEEPSLEEP:
    case SYSTEM_RESET_SDIO:
    case SYSTEM_RESET_REASON_COUNT:
      break;
  }
  return SYSTEM_RESET_CLASS_OTHER;
}

void system_health_describe_crash(const system_health_crash_t* crash, char* buf, size_t len) {
  if (buf == NULL || len == 0) return;
  buf[0] = '\0';
  if (crash == NULL) return;

  const char* what;
  switch ((system_reset_reason_t)crash->resetReason) {
    case SYSTEM_RESET_PANIC:    what = "panic"; break;
    case SYSTEM_RESET_INT_WDT:  what = "interrupt watchdog"; break;
    case SYSTEM_RESET_TASK_WDT: what = "hardware task watchdog"; break;
    case SYSTEM_RESET_WDT:      what = "watchdog"; break;
    case SYSTEM_RESET_SW:
      if (crash->noteCause == SYSTEM_RESTART_HEALTH_WATCHDOG) {
        what = "task watchdog";
      } else if (crash->noteCause == SYSTEM_RESTART_BOOT_OOM) {
        what = "out of memory at boot";
      } else {
        what = "software reset";
      }
      break;
    default:
      what = system_reset_reason_name((system_reset_reason_t)crash->resetReason);
      break;
  }

  char detail[SYSTEM_HEALTH_DETAIL_LEN];
  copy_printable(detail, sizeof(detail), crash->detail, sizeof(crash->detail));
  if (detail[0] != '\0') {
    snprintf(buf, len, "%s (%s)", what, detail);
  } else {
    snprintf(buf, len, "%s", what);
  }
  buf[len - 1] = '\0'; // a non-C99 host snprintf (MinGW msvcrt) may leave it unterminated
}

void system_health_on_boot(const system_health_record_t* prev, system_reset_reason_t reason,
                           const system_health_note_info_t* note, system_health_record_t* next,
                           system_health_decision_t* decision) {
  if (prev == NULL || next == NULL || decision == NULL) return;

  system_health_record_t rec = *prev; /* prev may alias next */
  memset(decision, 0, sizeof(*decision));
  if ((unsigned)reason >= (unsigned)SYSTEM_RESET_REASON_COUNT) reason = SYSTEM_RESET_UNKNOWN;

  bool haveNote = (note != NULL && note->valid);
  system_restart_cause_t cause = haveNote ? note->cause : SYSTEM_RESTART_NONE;
  if ((unsigned)cause >= (unsigned)SYSTEM_RESTART_CAUSE_COUNT) cause = SYSTEM_RESTART_NONE;

  system_reset_class_t cls = system_health_classify(reason, cause);
  decision->resetClass = cls;
  decision->restartRecovered = system_health_restart_recovered(reason, cause);

  uint32_t crashedBoot = rec.bootCount;
  // Mode of the previous (for a crash: the crashed) boot. A defaults boot is
  // always a safe-mode boot; both flags are checked so either one suffices.
  uint8_t prevSafe = (rec.lastBootSafe != 0 || rec.defaultsBoot != 0) ? 1u : 0u;
  rec.bootCount = sat_inc_u32(rec.bootCount);

  if (cls == SYSTEM_RESET_CLASS_BROWNOUT) {
    rec.brownoutCount = sat_inc_u32(rec.brownoutCount);
  }

  if (cls == SYSTEM_RESET_CLASS_CRASH) {
    rec.crashCount = sat_inc_u32(rec.crashCount);
    rec.crashStreak = sat_inc_u8(rec.crashStreak);

    system_health_crash_t* c = &rec.lastCrash;
    memset(c, 0, sizeof(*c));
    c->uptimeSec = haveNote ? note->uptimeSec : 0u;
    c->bootCount = crashedBoot;
    c->resetReason = (uint8_t)reason;
    c->noteCause = (uint8_t)cause;
    if (haveNote) copy_printable(c->detail, sizeof(c->detail), note->detail, sizeof(note->detail));

    if (rec.crashStreak >= SYSTEM_SAFE_MODE_CRASH_STREAK) {
      decision->safeMode = true;
      // ADR 0022: only a crash of a boot that already ran in safe mode means a
      // RECOVERY step (config load, Wi-Fi, web) may crash on the files: skip
      // them entirely. A crash of a normal boot (a FIELD step, e.g. in the
      // hourly retry) is handled by safe mode with the files.
      bool crashedInSafeMode = (prevSafe != 0);
      decision->configDefaults =
          crashedInSafeMode && rec.crashStreak >= SYSTEM_DEFAULTS_BOOT_CRASH_STREAK;
      char what[SYSTEM_HEALTH_REASON_LEN];
      system_health_describe_crash(c, what, sizeof(what));
      snprintf(decision->reason, sizeof(decision->reason), "%u crashes in a row, last: %s",
               (unsigned)rec.crashStreak, what);
      decision->reason[sizeof(decision->reason) - 1] = '\0'; // NUL-safe on any libc
    }
  } else if (cls != SYSTEM_RESET_CLASS_BROWNOUT && rec.defaultsBoot != 0 &&
             rec.crashStreak > SYSTEM_SAFE_MODE_CRASH_STREAK) {
    // ADR 0022: a planned restart / power cycle after a defaults boot tries
    // the files again; a still-crashing config is back in safe mode with the
    // files after one crash and on defaults after two. Never raises a streak.
    // Not on BROWNOUT: a supply that browns out on every defaults boot would
    // otherwise cycle 3-4-5 through the files.
    rec.crashStreak = (uint8_t)SYSTEM_SAFE_MODE_CRASH_STREAK;
    decision->streakLowered = true;
  }

  rec.defaultsBoot = decision->configDefaults ? 1u : 0u;
  rec.lastBootSafe = decision->safeMode ? 1u : 0u;
  memset(rec.reserved, 0, sizeof(rec.reserved));
  *next = rec;
}

void system_health_defaults_reason(uint8_t crashStreak, char* buf, size_t len) {
  if (buf == NULL || len == 0) return;
  snprintf(buf, len,
           "%u crashes in a row, also in safe mode: configuration files ignored, built-in defaults",
           (unsigned)crashStreak);
  buf[len - 1] = '\0'; // a non-C99 host snprintf (MinGW msvcrt) may leave it unterminated
}

bool system_health_mark_stable(system_health_record_t* rec) {
  if (rec == NULL || rec->crashStreak == 0) return false;
  rec->crashStreak = 0;
  return true;
}

bool system_health_stable_due(uint64_t uptimeMs) { return uptimeMs >= SYSTEM_STABLE_UPTIME_MS; }

bool system_health_retry_due(uint64_t safeModeUptimeMs) {
  return safeModeUptimeMs >= SYSTEM_SAFE_MODE_RETRY_MS;
}

system_health_tick_action_t system_health_tick_action(bool safeMode, bool stableReached,
                                                      uint64_t uptimeMs) {
  if (safeMode) {
    return system_health_retry_due(uptimeMs) ? SYSTEM_HEALTH_TICK_RETRY : SYSTEM_HEALTH_TICK_NONE;
  }
  if (!stableReached && system_health_stable_due(uptimeMs)) return SYSTEM_HEALTH_TICK_MARK_STABLE;
  return SYSTEM_HEALTH_TICK_NONE;
}
