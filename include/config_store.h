#ifndef CONFIG_STORE_H
#define CONFIG_STORE_H

/**
 * @file config_store.h
 * @brief Host-testable storage logic for the configuration files: atomic,
 *        validated saves with a backup, and the boot loader that falls back
 *        to the backup (ISS-002).
 *
 * No Arduino / LittleFS / FreeRTOS dependencies: every file system access
 * goes through a config_fs_ops_t table. config_service.cpp provides the
 * LittleFS-backed table; host tests provide an in-memory fake.
 *
 * Files (per config file): main `<path>`, temp `<path>.tmp`, backup
 * `<path>.bak`.
 *
 * Save (config_store_save_system / config_store_commit_tags):
 *   1. (system only) write the text to .tmp
 *   2. read .tmp back (system: must equal the text) and validate it STRICTLY:
 *      any fault (file-level, field, skipped or defaulted tag, missing system
 *      section) or a missing/empty/too large .tmp rejects the save:
 *      .tmp is removed, SYS_ERR_INVALID_PARAM, reasons in *result.
 *   3. read main: if it is usable (would load without a file-level fault),
 *      remove .bak and rename main -> .bak (main becomes the backup);
 *      if main exists but its content is unusable (bad JSON, too large...),
 *      remove it and keep the existing .bak (the last good file); if main
 *      does not exist, keep .bak; if main cannot be read at all
 *      (CONFIG_READ_FAILED), stop with SYS_ERR_FAIL (it may be good); if
 *      reading or parsing main runs out of memory, stop with
 *      SYS_ERR_NO_MEMORY (it may be good). Only a content fault makes main
 *      "unusable" here, never a memory or I/O failure.
 *   4. rename .tmp -> main.
 *   Step 3 on a defaults boot (config_store_set_current_unread): main is not
 *   read; an existing main is renamed to <path>.crashed (an older .crashed
 *   removed first); .bak is kept. If step 4 then fails, .crashed is renamed
 *   back to main. A power cut between the two renames leaves no main: the
 *   next (normal) boot loads .bak (or defaults); .crashed is never loaded.
 *   Running out of memory while reading or validating .tmp is
 *   SYS_ERR_NO_MEMORY too (the content was not judged): .tmp removed.
 *   Any storage failure: SYS_ERR_FAIL, a file-level fault in *result, .tmp
 *   removed (best effort), main or .bak left in place (if step 4 fails after
 *   main was moved, .bak is moved back).
 *   Rename is never assumed to overwrite an existing destination.
 *   A save never changes the running configuration.
 *
 * Boot load (config_store_load_system / config_store_load_tags):
 *   remove a leftover .tmp (interrupted save); load main; if main is unusable
 *   (missing, empty, too large, unreadable, bad JSON, wrong root, out of
 *   memory: a file-level fault, NOT mere field/tag faults) load .bak; if .bak
 *   is usable it is used, status->{system,tags}FromBackup = true and one
 *   file-level fault "<file>: <reason>, backup used" is recorded; otherwise
 *   defaults / 0 tags exactly as config_parse_* report them, plus
 *   "<file>: backup unusable too" if a non-empty .bak exists.
 *
 * Power-cut safety: after an interruption at any point of a save, the boot
 * loader loads either the complete old or the complete new file.
 *
 * Not reentrant: the functions share static scratch buffers and silence the
 * global fault hook while parsing candidates. Callers serialize them
 * (config_service holds a mutex).
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "config_parse.h"
#include "system_err.h"

/* ------------------------------------------------------------------ paths */

#define CONFIG_SYSTEM_PATH "/system_config.json"
#define CONFIG_SYSTEM_TMP_PATH "/system_config.json.tmp"
#define CONFIG_SYSTEM_BAK_PATH "/system_config.json.bak"

#define CONFIG_TAGS_PATH "/tag_config.json"
#define CONFIG_TAGS_TMP_PATH "/tag_config.json.tmp"   /* tag uploads stream here */
#define CONFIG_TAGS_BAK_PATH "/tag_config.json.bak"

/* Defaults boot (ADR 0022): a save keeps the unread file that was in use
 * here, one generation, for recovery over USB. Never read, loaded, used as a
 * fallback or removed by anything but the next such save. */
#define CONFIG_SYSTEM_CRASHED_PATH "/system_config.json.crashed"
#define CONFIG_TAGS_CRASHED_PATH "/tag_config.json.crashed"

/* Size limits, for loading and saving. Larger files are invalid content.
 * 256 KB for tags assumes PSRAM (BOARD_HAS_PSRAM: large malloc()s are served
 * from the 8 MB PSRAM); the file buffer plus the parsed JsonDocument need
 * roughly 2-3x the file size. Lower it for a board without PSRAM. */
#define CONFIG_SYSTEM_MAX_BYTES (16u * 1024u)
#define CONFIG_TAGS_MAX_BYTES (256u * 1024u)

/* ------------------------------------------------------------ file system */

typedef enum {
  CONFIG_READ_OK = 0,        /* *buf (malloc'd, NUL-terminated) / *len hold the content */
  CONFIG_READ_MISSING = 1,   /* file missing or 0 bytes */
  CONFIG_READ_TOO_LARGE = 2, /* larger than maxBytes; not read; reason set */
  CONFIG_READ_FAILED = 3,    /* not readable / no filesystem; reason set */
  CONFIG_READ_NO_MEMORY = 4  /* no memory for the read buffer; reason set */
} config_read_t;

typedef struct {
  /* true if the file exists */
  bool (*exists)(const char* path);
  /* true if the file is gone afterwards (also if it did not exist) */
  bool (*remove)(const char* path);
  /* true on success; must not be relied on to overwrite an existing `to` */
  bool (*rename)(const char* from, const char* to);
  /* create/truncate + write all bytes + close; true if every byte was written */
  bool (*write_all)(const char* path, const char* data, size_t len);
  /* reads the whole file into a malloc'd NUL-terminated buffer (caller
   * free()s it); *buf NULL and *len 0 unless CONFIG_READ_OK. For TOO_LARGE /
   * FAILED writes a short reason (<= 28 chars) into reason. */
  config_read_t (*read_all)(const char* path, size_t maxBytes, char** buf, size_t* len,
                            char* reason, size_t reasonLen);
} config_fs_ops_t;

/* ------------------------------------------------------------------- boot */

/* Loads the system config into *out following the boot order above and
 * records the result in *status (systemSource, systemFromBackup, faults).
 * Does not reset *status. Never fails: missing args -> defaults + fault. */
void config_store_load_system(const config_fs_ops_t* ops, config_system_t* out,
                              config_status_t* status);

/* Loads the tag list into *out (must be empty; free with
 * config_tag_list_free) following the boot order above; sets tagsSource,
 * tagsFromBackup, tagsLoaded, tagsSkipped and faults in *status. */
void config_store_load_tags(const config_fs_ops_t* ops, config_tag_list_t* out,
                            config_status_t* status);

/* ---------------------------------------------------------- defaults boot
 * ADR 0022 / ISS-042: after repeated crashes in safe mode the gateway boots
 * on built-in defaults without reading or parsing any configuration file
 * (main, .bak or .tmp): a file that crashes the parser or a recovery step
 * must not be touched again. */

/* Reason in the two faults below (<= 28 chars, see config_system_fallback). */
#define CONFIG_DEFAULTS_BOOT_REASON "not read after crashes"

/* Fills *sys with config_system_defaults() except wifi.ssid = "" (no Wi-Fi
 * station: hotspot only, ADR 0022; the parser's default "abcd" would start a
 * station), empties *tags (must be empty) and records in *status (not reset):
 * systemSource = tagsSource = CONFIG_SOURCE_DEFAULTS, tagsLoaded = 0 and the
 * file-level faults
 *   "system_config.json: not read after crashes, defaults used"
 *   "tag_config.json: not read after crashes, 0 tags".
 * Takes no file system: it cannot touch a file. Also switches saves to
 * "current file not read" (config_store_set_current_unread(true)) for the
 * rest of this boot. NULL args are ignored (nothing recorded for them). */
void config_store_load_defaults_boot(config_system_t* sys, config_tag_list_t* tags,
                                     config_status_t* status);

/* Save step 3 without reading the current main file (defaults boot: that
 * file may be what crashed the gateway; parsing it in the save would crash
 * the save too). When on, a save does not judge the current main: an
 * existing main is renamed, unread, to CONFIG_*_CRASHED_PATH (replacing an
 * older one) and the existing .bak stays the backup. Main is the prime
 * suspect of the crash, so it must not become the boot fallback, but it may
 * be good (the crash came from the other file), so it is kept for USB
 * recovery. The new file is still validated strictly. Off at start;
 * config_store_load_defaults_boot() turns it on (for both files). A
 * successful save turns it off for its own file: main is then this boot's
 * validated file, so a second save on the same boot treats it normally
 * (main -> .bak) and the unread file stays in .crashed. */
void config_store_set_current_unread(bool on);

/* True if the last config_store_save_system / config_store_commit_tags
 * returned SYS_OK and moved the unread main to CONFIG_*_CRASHED_PATH (for the
 * caller's log line). False after any other outcome. Same serialization as
 * the saves. */
bool config_store_last_save_kept_crashed(void);

/* ------------------------------------------------------------------- save */

/* Saves `text` (len bytes, need not be NUL-terminated) as the system config.
 * *result is reset and then describes the outcome (fault messages; only the
 * fault fields are meaningful).
 * Returns SYS_OK (saved: main holds the new file, .bak the previous usable
 * one), SYS_ERR_INVALID_PARAM (rejected or bad arguments; nothing changed),
 * SYS_ERR_NO_MEMORY (not enough memory to validate the new file or to check
 * the current one; nothing changed, .tmp removed), SYS_ERR_FAIL (storage
 * failure; see the header comment). */
sys_status_t config_store_save_system(const config_fs_ops_t* ops, const char* text, size_t len,
                                      config_status_t* result);

/* Validates CONFIG_TAGS_TMP_PATH (already written by the caller) and swaps
 * it in. Same results as config_store_save_system; a missing or empty .tmp
 * (empty upload) is rejected. */
sys_status_t config_store_commit_tags(const config_fs_ops_t* ops, config_status_t* result);

/* Removes CONFIG_TAGS_TMP_PATH (aborted upload). */
void config_store_discard_tags(const config_fs_ops_t* ops);

/* ---------------------------------------------------------- legacy files */

/* The portal page older firmware served from LittleFS; it is built into the
 * firmware now (ADR 0006), so the file is dead weight. */
#define CONFIG_LEGACY_PORTAL_PATH "/index.html"

typedef enum {
  CONFIG_LEGACY_NONE = 0,     /* nothing to remove (or ops invalid) */
  CONFIG_LEGACY_REMOVED = 1,  /* the file existed and was removed */
  CONFIG_LEGACY_FAILED = 2    /* the file exists but could not be removed */
} config_legacy_t;

/* Removes CONFIG_LEGACY_PORTAL_PATH if it exists. Call once after a
 * successful mount. Never records a fault (not a configuration problem). */
config_legacy_t config_store_remove_legacy(const config_fs_ops_t* ops);

/* ----------------------------------------------------- tag upload tracking
 * Bookkeeping for a tag upload streamed into CONFIG_TAGS_TMP_PATH chunk by
 * chunk (config_service owns the file handle and the lock). Errors are
 * sticky: once a chunk is refused or a write was short, the upload can only
 * be finished with that error or discarded. */

typedef struct {
  bool active;       /* between start and finish/abort */
  bool tooLarge;     /* a chunk would have exceeded CONFIG_TAGS_MAX_BYTES */
  bool writeFailed;  /* a write stored fewer bytes than asked */
  size_t bytes;      /* bytes stored so far */
} config_tags_upload_t;

/* Marks an upload as started (active, counters cleared). */
void config_tags_upload_start(config_tags_upload_t* u);

/* May `len` more bytes be written? SYS_OK yes; SYS_ERR_INVALID_STATE no
 * upload; SYS_ERR_INVALID_PARAM the total would exceed CONFIG_TAGS_MAX_BYTES
 * (sticky) or u NULL; SYS_ERR_FAIL an earlier write failed. */
sys_status_t config_tags_upload_accept(config_tags_upload_t* u, size_t len);

/* Records a write of `asked` bytes that stored `written`. */
void config_tags_upload_wrote(config_tags_upload_t* u, size_t asked, size_t written);

/* Ends the upload (active = false) and says whether the .tmp may be
 * committed. *result is reset. SYS_OK commit it; SYS_ERR_INVALID_PARAM too
 * large ("tag_config.json: larger than N bytes"); SYS_ERR_FAIL a write
 * failed ("tag_config.json: save failed, cannot write temp file");
 * SYS_ERR_INVALID_STATE no upload was started (fault recorded too);
 * SYS_ERR_INVALID_PARAM with no fault if result is NULL (upload untouched). */
sys_status_t config_tags_upload_finish(config_tags_upload_t* u, config_status_t* result);

/* Ends the upload without committing. SYS_ERR_INVALID_STATE if none. */
sys_status_t config_tags_upload_abort(config_tags_upload_t* u);

/* ------------------------------------------------------------- save lock
 * One lock serializes saves and tag uploads. A save holds it for one call; a
 * tag upload holds it from begin to commit/discard, identified by an upload
 * id. An upload without activity (begin, or the end of a write) for
 * CONFIG_UPLOAD_STALE_MS is abandoned (e.g. the client disconnected): the
 * next save or begin reclaims the lock, and every later call with the old id
 * fails with SYS_ERR_INVALID_STATE. An upload inside a call (inCall) is never
 * reclaimed, so a reclaim and a running write cannot both proceed.
 *
 * Pure bookkeeping, no I/O, O(1): the caller runs each function inside its
 * own critical section and does the file work outside it. Times are
 * millisecond counters that may wrap (unsigned subtraction). A negative age
 * (now before the last activity, read as int32_t) is never stale; take then
 * re-anchors the activity time to now, so an upload idle for more than 2^31
 * ms (which also looks negative) is reclaimable 30 s later. */

#define CONFIG_UPLOAD_STALE_MS 30000u

typedef enum {
  CONFIG_LOCK_FREE = 0,
  CONFIG_LOCK_SAVE = 1,   /* config_save_system / config_store_save_system */
  CONFIG_LOCK_UPLOAD = 2  /* a tag upload (uploadId) */
} config_lock_owner_t;

typedef struct {
  config_lock_owner_t owner;
  uint32_t uploadId;        /* id of the current upload (owner UPLOAD) */
  uint32_t nextId;          /* last id handed out; ids are never 0 */
  uint32_t lastActivityMs;  /* begin or end of the last call of the upload */
  bool inCall;              /* the upload owner is inside begin/write/commit/discard */
  config_tags_upload_t upload;
} config_save_lock_t;

/* Takes the lock for `who` (CONFIG_LOCK_SAVE or CONFIG_LOCK_UPLOAD).
 * SYS_OK: taken. *reclaimed (required) is true if a stale upload was dropped:
 * the caller must close its file and remove CONFIG_TAGS_TMP_PATH. For
 * CONFIG_LOCK_UPLOAD a new upload is started (*uploadId set, required; the
 * lock is left inCall: end begin with config_lock_leave_upload).
 * SYS_ERR_BUSY: held by a save, or by an upload that is in a call or not
 * stale. SYS_ERR_INVALID_PARAM: bad arguments. */
sys_status_t config_lock_take(config_save_lock_t* l, config_lock_owner_t who, uint32_t nowMs,
                              uint32_t* uploadId, bool* reclaimed);

/* Releases a lock taken for a save (owner -> FREE). */
void config_lock_release(config_save_lock_t* l);

/* Enters a call of upload `uploadId` (write/commit/discard): SYS_OK (inCall
 * set, activity time updated); SYS_ERR_INVALID_STATE if that upload is not
 * the current one (never begun, ended, or reclaimed); SYS_ERR_BUSY if it is
 * already inside a call. */
sys_status_t config_lock_enter_upload(config_save_lock_t* l, uint32_t uploadId, uint32_t nowMs);

/* Leaves the call entered above (or the begin) of upload `uploadId`:
 * activity time updated; endUpload: the upload is over and the lock becomes
 * FREE. Ignored if uploadId is not the current upload. */
void config_lock_leave_upload(config_save_lock_t* l, uint32_t uploadId, uint32_t nowMs,
                              bool endUpload);

#endif
