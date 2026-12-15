#ifndef SYSTEM_HEALTH_RECORD_H
#define SYSTEM_HEALTH_RECORD_H

/**
 * @file system_health_record.h
 * @brief Host-testable boot record and safe-mode decision (ISS-005).
 *
 * No Arduino / FreeRTOS / ESP-IDF dependencies. The target glue
 * (system_health.cpp) maps esp_reset_reason() to system_reset_reason_t, keeps
 * the restart-cause note in RTC memory and the record in NVS, and calls the
 * functions below.
 *
 * Restart-cause note: written by system_restart() right before every restart
 * the firmware initiates, read (and cleared) once at the next boot. It tells a
 * software reset that was planned from one that was a crash (health watchdog,
 * out of memory at boot). A note with cause NONE is a breadcrumb: it only
 * carries the uptime, so a crash without a note still has an approximate
 * uptime. Magic + CRC-32: garbage (RTC memory after power-on) reads as "no
 * note".
 *
 * Classification of the previous reset:
 *   CRASH    PANIC, INT_WDT, TASK_WDT (whatever the note says); WDT without a
 *            planned note (no note, note NONE, HEALTH_WATCHDOG, BOOT_OOM); SW
 *            with note HEALTH_WATCHDOG or BOOT_OOM
 *   PLANNED  SW or WDT with note PLANNED, SAFE_MODE_RETRY or USER_NORMAL_BOOT
 *   POWER    POWERON, EXT
 *   BROWNOUT BROWNOUT
 *   OTHER    UNKNOWN, DEEPSLEEP, SDIO, SW without a valid note (or note NONE)
 *
 * WDT with a planned note (ISS-047, "restart recovered"): the note proves the
 * firmware itself started a planned restart, and an RTC watchdog finished it:
 * IDF's flash-boot watchdog after a ROM boot that failed after the CPU reset,
 * or the 5 s fallback system_restart() arms when a shutdown handler hangs. No
 * crash is counted (streak, crashCount and lastCrash unchanged), but the
 * decision flags it (restartRecovered). PANIC, INT_WDT and TASK_WDT with a
 * planned note stay crashes: they fire only while the app runs (a panic, or a
 * task / interrupt that hung while or before restarting), never in the ROM.
 * A crash during a restart that wins the note race is a HEALTH_WATCHDOG /
 * BOOT_OOM note, so WDT with it stays a crash.
 *
 * Safe mode (B2, no "exit safe mode" flag): the previous reset is a CRASH and
 * the crash streak, after counting it, is >= SYSTEM_SAFE_MODE_CRASH_STREAK.
 * Every other reset boots normally and leaves the streak unchanged, so it is
 * one normal attempt: if that boot crashes before it is stable, the next boot
 * is safe mode again. Only "stable" (SYSTEM_STABLE_UPTIME_MS of uptime in a
 * normal boot) clears the streak. In safe mode the firmware restarts itself
 * (SAFE_MODE_RETRY) after SYSTEM_SAFE_MODE_RETRY_MS: one normal attempt.
 *
 * Defaults boot (ISS-042, ADR 0022): safe mode on built-in defaults
 * (configDefaults), the config module does not read the configuration files
 * at all. It is for a crash that safe mode did not stop, i.e. a crash in a
 * RECOVERY step (config load, Wi-Fi, web). The record remembers the mode of
 * its last counted boot: lastBootSafe (safe mode, with or without defaults)
 * and defaultsBoot (on defaults). Rules:
 *  - A CRASH reset whose streak, after counting it, is
 *    >= SYSTEM_DEFAULTS_BOOT_CRASH_STREAK AND whose crashed boot ran in safe
 *    mode (lastBootSafe) is a defaults boot. A crash of a normal boot never
 *    is: a configuration that only crashes a FIELD step (Modbus, MQTT,
 *    acquisition) is caught by safe mode and only crashes in the normal
 *    attempts of the hourly retry, so it stays in safe mode with the files
 *    (files visible, site Wi-Fi up) whatever the streak, as before ISS-042.
 *    A config that crashes a RECOVERY step crashes in every boot: boots 1-2
 *    normal, 3-4 safe mode, from the 5th on defaults (boot 4 ran in safe
 *    mode).
 *  - A non-crash reset right after a defaults boot, except BROWNOUT (portal
 *    save, "Restart normally", the hourly retry, a planned restart finished
 *    by the RTC watchdog, power-on, EXT, OTHER), lowers a streak above
 *    SYSTEM_SAFE_MODE_CRASH_STREAK to exactly that value (3; never raises
 *    one) and is then the usual normal attempt with the files. A config that
 *    still crashes goes to safe mode with the files at the next crash (4) and
 *    back to defaults at the one after (5, crashed in safe mode): "returns to
 *    defaults after two crashes" (ADR 0022). BROWNOUT keeps the streak (a
 *    supply that browns out on every defaults boot must not cycle 3-4-5).
 *  - Any other non-crash reset keeps the streak (ADR 0012).
 * Decision matrix (streak after counting / lowering at this boot):
 *   CRASH,     streak 1..2                               normal
 *   CRASH,     streak 3..4                               safe mode, files
 *   CRASH,     streak >= 5, crashed boot normal          safe mode, files
 *   CRASH,     streak >= 5, crashed boot safe/defaults   safe mode, built-in defaults
 *   not CRASH, not BROWNOUT, previous boot defaults      normal, files, streak min(streak, 3)
 *   not CRASH, otherwise                                 normal, files (streak unchanged)
 * Every boot sets lastBootSafe and defaultsBoot to its own decision.
 * "Stable" still clears the streak.
 *
 * Persistence of the streak (ADR 0012, extended for ADR 0022): the RTC mirror
 * is written at every boot and survives every reset except a power loss
 * (panic, watchdogs, software), so a crash loop without power loss always
 * reaches 5, with lastBootSafe from the boot that crashed. NVS gets every
 * streak change up to SYSTEM_HEALTH_NVS_STREAK_CAP (= 5)
 * (system_health_nvs_write_needed), so after a power loss NVS has the streak
 * of the last boot that passed the "health record" step (capped at 5). The
 * two mode flags have no NVS write rule of their own; they go along with
 * every write (the usual way into defaults is the 4 -> 5 step, which is
 * written). That suffices: lastBootSafe is only read at a crash reset, which
 * keeps the RTC mirror (never older than NVS); after a power loss the
 * power-on boot is a non-crash boot and sets it itself. defaultsBoot is read
 * at a power-on only for the lowering, and the mode sequence after power-on
 * is the same with or without it: the power-on boot is a normal attempt,
 * its crash gives safe mode with the files (streak 4 if lowered, or >= 5 but
 * crashed in a normal boot), the next crash gives defaults; only the streak
 * number shown differs. (A write rule on the flags would write at boot rate
 * in a crash / brownout alternation and break the ADR 0012 wear bound.)
 * Crashes needed to reach defaults after power returns: max(2, 5 - streak)
 * (a defaults boot needs a crash in safe mode first). Worst case after a power loss mid-loop
 * (NVS readable and writable): the NVS blob write of the last boot was
 * interrupted (NVS keeps the old blob, atomic), so NVS is one step behind:
 * at most one crash more. If NVS was unreadable (READ_ERROR) or a write
 * failed in those boots, NVS lags by those boots' steps; the portal / log
 * show storageOk false.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------- constants */

#define SYSTEM_SAFE_MODE_CRASH_STREAK 3u
/* ADR 0022: from this streak (two more crashes after safe mode began) safe
 * mode runs on built-in defaults, the configuration files are not read. */
#define SYSTEM_DEFAULTS_BOOT_CRASH_STREAK 5u

/* The two times below may be overridden with -D only in the fault-injection
 * build (platformio.ini env:esp32-s3-relay-1ch-faultinject: 1 min / 2 min), so
 * hardware tests of stable / retry do not take hours. Production and the host
 * tests use the values here; an override without GATEWAY_FAULT_INJECTION is a
 * build error. Pass them as unsigned long long (e.g. 60000ULL). */
#if !defined(GATEWAY_FAULT_INJECTION) && \
    (defined(SYSTEM_STABLE_UPTIME_MS) || defined(SYSTEM_SAFE_MODE_RETRY_MS))
#error "SYSTEM_STABLE_UPTIME_MS / SYSTEM_SAFE_MODE_RETRY_MS may only be overridden in the fault-injection build"
#endif
#ifndef SYSTEM_STABLE_UPTIME_MS
#define SYSTEM_STABLE_UPTIME_MS (10ULL * 60ULL * 1000ULL)     /* 10 min */
#endif
#ifndef SYSTEM_SAFE_MODE_RETRY_MS
#define SYSTEM_SAFE_MODE_RETRY_MS (60ULL * 60ULL * 1000ULL)   /* 60 min */
#endif

/* Detail of a note / crash (task or boot step name): at most 23 chars + NUL. */
#define SYSTEM_HEALTH_DETAIL_LEN 24
/* Safe-mode reason text for the portal, NUL-terminated. */
#define SYSTEM_HEALTH_REASON_LEN 96
/* Defaults-boot reason text (system_health_defaults_reason), NUL-terminated. */
#define SYSTEM_HEALTH_DEFAULTS_REASON_LEN 96

#define SYSTEM_HEALTH_NOTE_MAGIC 0x45544F4Eu   /* "NOTE" */
#define SYSTEM_HEALTH_RECORD_MAGIC 0x48544C48u /* "HLTH" */
#define SYSTEM_HEALTH_RECORD_VERSION 1u

/* ----------------------------------------------------------------- enums */

/* Own copy of esp_reset_reason_t (IDF 4.4); the glue maps it explicitly, any
 * value it does not know becomes UNKNOWN. Stored in the record: never
 * renumber, only append. */
typedef enum {
  SYSTEM_RESET_UNKNOWN = 0,
  SYSTEM_RESET_POWERON = 1,
  SYSTEM_RESET_EXT = 2,
  SYSTEM_RESET_SW = 3,
  SYSTEM_RESET_PANIC = 4,
  SYSTEM_RESET_INT_WDT = 5,
  SYSTEM_RESET_TASK_WDT = 6,
  SYSTEM_RESET_WDT = 7,
  SYSTEM_RESET_DEEPSLEEP = 8,
  SYSTEM_RESET_BROWNOUT = 9,
  SYSTEM_RESET_SDIO = 10,
  SYSTEM_RESET_REASON_COUNT
} system_reset_reason_t;

/* Why the firmware restarted itself (the note). Stored in RTC memory and in
 * the record: never renumber, only append. */
typedef enum {
  SYSTEM_RESTART_NONE = 0,             /* no restart requested (breadcrumb) */
  SYSTEM_RESTART_PLANNED = 1,          /* config saved, user reboot */
  SYSTEM_RESTART_SAFE_MODE_RETRY = 2,  /* safe mode: periodic normal attempt */
  SYSTEM_RESTART_USER_NORMAL_BOOT = 3, /* portal "restart normally" button */
  SYSTEM_RESTART_HEALTH_WATCHDOG = 4,  /* a watched task missed its budget */
  SYSTEM_RESTART_BOOT_OOM = 5,         /* out of memory in a RECOVERY boot step */
  SYSTEM_RESTART_CAUSE_COUNT
} system_restart_cause_t;

typedef enum {
  SYSTEM_RESET_CLASS_OTHER = 0,
  SYSTEM_RESET_CLASS_CRASH = 1,
  SYSTEM_RESET_CLASS_PLANNED = 2,
  SYSTEM_RESET_CLASS_POWER = 3,
  SYSTEM_RESET_CLASS_BROWNOUT = 4,
  SYSTEM_RESET_CLASS_COUNT
} system_reset_class_t;

/* Short ASCII names for logs and JSON. Never NULL; out of range: "unknown".
 * Reset reasons: "unknown", "power_on", "external", "software", "panic",
 * "int_wdt", "task_wdt", "wdt", "deep_sleep", "brownout", "sdio".
 * Causes: "none", "planned", "safe_mode_retry", "user_normal_boot",
 * "health_watchdog", "boot_oom".
 * Classes: "other", "crash", "planned", "power", "brownout". */
const char* system_reset_reason_name(system_reset_reason_t reason);
const char* system_restart_cause_name(system_restart_cause_t cause);
const char* system_reset_class_name(system_reset_class_t cls);

/* ------------------------------------------------------------------ CRC */

/* CRC-32 (IEEE 802.3, reflected 0xEDB88320, init and final xor 0xFFFFFFFF;
 * "123456789" -> 0xCBF43926). data NULL or len 0 gives the CRC of nothing. */
uint32_t system_health_crc32(const void* data, size_t len);

/* ----------------------------------------------------------------- note */

/* RTC_NOINIT layout. Explicit padding, no implicit holes (CRC over raw bytes). */
typedef struct {
  uint32_t magic;     /* SYSTEM_HEALTH_NOTE_MAGIC */
  uint8_t cause;      /* system_restart_cause_t */
  uint8_t reserved[3];
  uint32_t uptimeSec; /* uptime of the boot that wrote it */
  char detail[SYSTEM_HEALTH_DETAIL_LEN];
  uint32_t crc;       /* CRC-32 of every byte before this field */
} system_health_note_t;

/* A note as read at boot. */
typedef struct {
  bool valid;                            /* false: no note (fields zero / "") */
  system_restart_cause_t cause;
  uint32_t uptimeSec;
  char detail[SYSTEM_HEALTH_DETAIL_LEN]; /* printable ASCII, NUL-terminated */
} system_health_note_info_t;

/* Fills *note (magic, CRC). cause out of range is stored as NONE. detail may be
 * NULL (""); it is truncated to SYSTEM_HEALTH_DETAIL_LEN - 1 chars and every
 * byte outside printable ASCII becomes '?'. No-op if note is NULL. */
void system_health_note_make(system_health_note_t* note, system_restart_cause_t cause,
                             const char* detail, uint32_t uptimeSec);

/* Decodes *note into *out. Invalid (NULL, wrong magic or CRC, cause out of
 * range, detail not NUL-terminated) gives valid=false, cause NONE, uptime 0,
 * detail "". Non-printable bytes in a valid detail become '?'. */
void system_health_note_read(const system_health_note_t* note, system_health_note_info_t* out);

/* True for the causes that make a software reset a crash: HEALTH_WATCHDOG and
 * BOOT_OOM (the same rule as system_health_classify() for SW). Anything else,
 * out of range included: false. */
bool system_health_cause_is_crash(system_restart_cause_t cause);

/* Two system_restart() calls can overlap (e.g. the monitor's watchdog restart
 * and the web reboot timer on the esp_timer task). Decides whether the
 * incoming call writes its note. restarting false (first caller): always true.
 * restarting true (a restart is already in progress, current = the cause it
 * noted): only a crash cause replaces a non-crash one, so a crash is never
 * recorded as planned and always counts toward the crash streak; otherwise the
 * first note stays (between two crashes the first one is the root cause).
 * incoming out of range: false while restarting. */
bool system_health_restart_note_replace(bool restarting, system_restart_cause_t current,
                                        system_restart_cause_t incoming);

/* --------------------------------------------------------------- record */

typedef struct {
  uint32_t uptimeSec;   /* uptime of the crashed boot from the note; 0 = unknown */
  uint32_t bootCount;   /* bootCount of the crashed boot (record value before
                           the boot that detected it was counted) */
  uint8_t resetReason;  /* system_reset_reason_t */
  uint8_t noteCause;    /* system_restart_cause_t, NONE if there was no note */
  uint8_t reserved[2];
  char detail[SYSTEM_HEALTH_DETAIL_LEN]; /* task / step name from the note, or "" */
} system_health_crash_t;

typedef struct {
  uint32_t bootCount;     /* saturating */
  uint32_t crashCount;    /* saturating */
  uint32_t brownoutCount; /* saturating */
  uint8_t crashStreak;    /* crashes since the last stable boot, saturating at 255 */
  uint8_t defaultsBoot;   /* 1: the last counted boot ran on built-in defaults
                             (ADR 0022), 0 otherwise. Was a reserved byte (always
                             0) in older blobs of the same version and size, so
                             they read as "not a defaults boot"; decode maps any
                             value other than 1 to 0. */
  uint8_t lastBootSafe;   /* 1: the last counted boot ran in safe mode (with or
                             without defaults), 0 otherwise. Former reserved
                             byte, same rules as defaultsBoot. */
  uint8_t reserved[1];
  system_health_crash_t lastCrash; /* all zero: none recorded */
} system_health_record_t;

/* Storage layout (NVS blob and the RTC_NOINIT mirror). */
typedef struct {
  uint32_t magic;   /* SYSTEM_HEALTH_RECORD_MAGIC */
  uint16_t version; /* SYSTEM_HEALTH_RECORD_VERSION */
  uint16_t size;    /* sizeof(system_health_record_t) */
  system_health_record_t rec;
  uint32_t crc;     /* CRC-32 of every byte before this field */
} system_health_blob_t;

/* Fills *out from *rec (magic, version, size, CRC). No-op if either is NULL. */
void system_health_blob_encode(const system_health_record_t* rec, system_health_blob_t* out);

/* True if data/len is a blob of this version with a good CRC; *out gets the
 * record (reasons/causes out of range clamped to UNKNOWN/NONE, detail
 * NUL-terminated and printable). False (out zeroed) for NULL, wrong length,
 * magic, version, size or CRC. out may not be NULL (returns false). */
bool system_health_blob_decode(const void* data, size_t len, system_health_record_t* out);

typedef enum {
  SYSTEM_HEALTH_SRC_FRESH = 0, /* nothing valid: counters start at 0 */
  SYSTEM_HEALTH_SRC_NVS = 1,
  SYSTEM_HEALTH_SRC_RTC = 2,   /* RTC mirror: NVS missing, unreadable or older */
} system_health_source_t;

const char* system_health_source_name(system_health_source_t src); /* "fresh", "nvs", "rtc" */

/* Chooses the record to continue from. nvs / rtc are NULL when that copy is
 * missing or invalid. Both valid: the higher bootCount wins; equal: the RTC
 * mirror. The mirror is written before NVS on every store, so it is never
 * older than NVS while it is valid; a newer mirror means an NVS write failed
 * (at boot: higher bootCount; at "stable": same bootCount, streak cleared).
 * Neither: a zeroed record (FRESH). out may not be NULL. */
system_health_source_t system_health_record_select(const system_health_record_t* nvs,
                                                   const system_health_record_t* rtc,
                                                   system_health_record_t* out);

/* ------------------------------------------------------- NVS write policy */

/* The RTC mirror is written on every store; NVS only when this says so, to
 * bound flash wear in a boot loop (the nvs partition is 20 KB and shared with
 * Wi-Fi / PHY data). */
#define SYSTEM_HEALTH_NVS_MAX_LAG_BOOTS 16u
/* Every crash streak change up to this value is written to NVS at once (the
 * highest threshold that has to survive a power loss: defaults boot). */
#define SYSTEM_HEALTH_NVS_STREAK_CAP SYSTEM_DEFAULTS_BOOT_CRASH_STREAK

/* Outcome of reading the NVS copy at boot. */
typedef enum {
  SYSTEM_HEALTH_NVS_READ_OK = 0,    /* read worked (content valid or not) */
  SYSTEM_HEALTH_NVS_READ_NONE = 1,  /* nothing stored, or a blob of another size */
  SYSTEM_HEALTH_NVS_READ_ERROR = 2, /* any other error: NVS content unknown */
} system_health_nvs_read_t;

/* True if next must be written to NVS. inNvs is the record NVS holds now
 * (decoded at boot, then whatever was last written successfully), NULL if NVS
 * holds no valid record.
 *  - READ_ERROR: never (this boot). A transient read error with a garbage
 *    mirror selects a fresh record; writing it would destroy a good NVS copy.
 *  - inNvs NULL (first boot, erased, corrupt, other version): yes.
 *  - The crash streak capped at SYSTEM_HEALTH_NVS_STREAK_CAP differs between
 *    inNvs and next: yes. So 0->1->2->3->4->5 and every clear to 0 are
 *    persisted, a streak above 5 only through the lag rule (safe mode and
 *    the defaults boot only need ">= threshold" to survive a power-off).
 *  - defaultsBoot and lastBootSafe are never a reason of their own; they are
 *    written along with every other write (see "Persistence" at the top for
 *    why that suffices). A trigger on them would write at boot rate in a
 *    crash / brownout alternation.
 *  - next->bootCount is SYSTEM_HEALTH_NVS_MAX_LAG_BOOTS or more ahead of
 *    inNvs (or behind it): yes.
 *  - otherwise no.
 * In any boot loop (crash, brownout, planned) this is at most the streak
 * steps (<= SYSTEM_HEALTH_NVS_STREAK_CAP) plus one write per
 * SYSTEM_HEALTH_NVS_MAX_LAG_BOOTS boots; a crash loop on defaults writes
 * nothing more. A config that keeps crashing after each restart from defaults
 * costs 3 writes per cycle (3, 4, 5); a cycle needs a non-crash reset (portal
 * save, hourly retry, power cycle), so this is bounded by those. A loop of
 * crashes and brownouts writes no more than a crash loop. A power-off
 * loses at most the last
 * SYSTEM_HEALTH_NVS_MAX_LAG_BOOTS - 1 boots of counter increments.
 * next NULL: false. */
bool system_health_nvs_write_needed(system_health_nvs_read_t read,
                                    const system_health_record_t* inNvs,
                                    const system_health_record_t* next);

/* ------------------------------------------------------------- decision */

/* True for the causes system_restart() writes for a restart that is not a
 * crash: PLANNED, SAFE_MODE_RETRY, USER_NORMAL_BOOT. NONE (breadcrumb), the
 * crash causes and anything out of range: false. */
bool system_health_cause_is_planned(system_restart_cause_t cause);

/* ISS-047: true if the previous reset is a planned restart that the RTC
 * watchdog finished: reason WDT and a valid note with a planned cause
 * (system_health_cause_is_planned). See "Classification" at the top. */
bool system_health_restart_recovered(system_reset_reason_t reason,
                                     system_restart_cause_t noteCause);

/* Classifies the previous reset (rules at the top). noteCause is NONE when
 * there was no valid note. */
system_reset_class_t system_health_classify(system_reset_reason_t reason,
                                            system_restart_cause_t noteCause);

typedef struct {
  system_reset_class_t resetClass;
  bool restartRecovered; /* system_health_restart_recovered(): planned restart
                            that needed the RTC watchdog (class PLANNED) */
  bool safeMode;
  bool configDefaults;   /* ADR 0022: safe mode on built-in defaults, the
                            configuration files are not read (implies safeMode) */
  bool streakLowered;    /* ADR 0022: non-crash, non-brownout reset after a
                            defaults boot, the streak was lowered to
                            SYSTEM_SAFE_MODE_CRASH_STREAK */
  char reason[SYSTEM_HEALTH_REASON_LEN]; /* safe-mode reason, "" when not in safe mode */
} system_health_decision_t;

/* The boot update. next = prev with: bootCount + 1; BROWNOUT: brownoutCount
 * + 1; CRASH: crashCount + 1, crashStreak + 1, lastCrash filled from the
 * reason and the note; neither CRASH nor BROWNOUT after a defaults boot
 * (prev->defaultsBoot): crashStreak lowered to SYSTEM_SAFE_MODE_CRASH_STREAK
 * if above it; defaultsBoot = this boot's configDefaults, lastBootSafe = this
 * boot's safeMode. configDefaults needs prev->lastBootSafe (or
 * prev->defaultsBoot). All counters saturate. note may
 * be NULL (no note).
 * prev and next may be the same object. decision gets the class, safe mode,
 * configDefaults (decision matrix at the top) and the safe-mode reason text
 * ("3 crashes in a row, last: task watchdog (acquisition)").
 * No-op if prev, next or decision is NULL. */
void system_health_on_boot(const system_health_record_t* prev, system_reset_reason_t reason,
                           const system_health_note_info_t* note, system_health_record_t* next,
                           system_health_decision_t* decision);

/* Human description of a crash for logs and the portal: "panic",
 * "interrupt watchdog", "hardware task watchdog", "watchdog",
 * "task watchdog" (HEALTH_WATCHDOG note), "out of memory at boot" (BOOT_OOM
 * note), "<detail>" appended in parentheses if non-empty, e.g.
 * "task watchdog (acquisition)". Always NUL-terminated (truncated to len). */
void system_health_describe_crash(const system_health_crash_t* crash, char* buf, size_t len);

/* Why this boot runs on built-in defaults, for the portal and logs (ADR 0022):
 * "<streak> crashes in a row, also in safe mode: configuration files ignored,
 * built-in defaults". Always NUL-terminated (truncated to
 * len); fits SYSTEM_HEALTH_DEFAULTS_REASON_LEN for every streak. No-op if buf
 * is NULL or len 0. */
void system_health_defaults_reason(uint8_t crashStreak, char* buf, size_t len);

/* Marks a normal boot stable: crashStreak = 0. Returns true if the record
 * changed (a write is needed). Never call it in safe mode. NULL: false. */
bool system_health_mark_stable(system_health_record_t* rec);

/* uptimeMs >= SYSTEM_STABLE_UPTIME_MS. */
bool system_health_stable_due(uint64_t uptimeMs);

/* Safe-mode uptime >= SYSTEM_SAFE_MODE_RETRY_MS. */
bool system_health_retry_due(uint64_t safeModeUptimeMs);

typedef enum {
  SYSTEM_HEALTH_TICK_NONE = 0,
  SYSTEM_HEALTH_TICK_MARK_STABLE = 1, /* normal boot reached stable: clear the streak */
  SYSTEM_HEALTH_TICK_RETRY = 2,       /* safe mode: restart with SAFE_MODE_RETRY */
} system_health_tick_action_t;

/* What the 1 s monitor tick has to do. Normal mode: MARK_STABLE once
 * (stableReached false) when stable is due. Safe mode: RETRY when the retry is
 * due; never MARK_STABLE. */
system_health_tick_action_t system_health_tick_action(bool safeMode, bool stableReached,
                                                      uint64_t uptimeMs);

#ifdef __cplusplus
}
#endif

#endif
