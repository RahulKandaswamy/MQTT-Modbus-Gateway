// Host-testable storage logic for the config files: atomic validated saves
// with a backup, and the boot loader with backup fallback (ISS-002).
// No Arduino / LittleFS / FreeRTOS includes here (see config_store.h).

#include "config_store.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ============================================================ file table */

typedef enum { KIND_SYSTEM, KIND_TAGS } file_kind_t;

typedef struct {
  file_kind_t kind;
  const char* name;  // fault prefix, matches config_fault_is_file_level()
  const char* path;
  const char* tmp;
  const char* bak;
  const char* crashed;  // defaults-boot saves only; never read
  size_t maxBytes;
} file_desc_t;

static const file_desc_t kSystemFile = {KIND_SYSTEM,           "system_config.json",
                                        CONFIG_SYSTEM_PATH,    CONFIG_SYSTEM_TMP_PATH,
                                        CONFIG_SYSTEM_BAK_PATH, CONFIG_SYSTEM_CRASHED_PATH,
                                        CONFIG_SYSTEM_MAX_BYTES};
static const file_desc_t kTagsFile = {KIND_TAGS,           "tag_config.json",
                                      CONFIG_TAGS_PATH,    CONFIG_TAGS_TMP_PATH,
                                      CONFIG_TAGS_BAK_PATH, CONFIG_TAGS_CRASHED_PATH,
                                      CONFIG_TAGS_MAX_BYTES};

// Scratch for candidate files (boot: main + backup; save: current main).
// Static to keep ~1.7 KB off the caller's stack (saves run on the httpd
// task). Not reentrant: callers serialize (see config_store.h).
static config_status_t gCandMain;
static config_status_t gCandBak;
static config_system_t gScratchSystem;

#define REASON_LEN 40

// Defaults boot (ADR 0022): saves must not read the current main file, per
// file kind (index file_kind_t). Set at boot (config init), before any save
// can run; cleared for a kind once a save of that kind succeeded (main is
// then a file this boot wrote and validated, and the unread one is safe in
// .crashed: a second save must not push it out).
static bool gCurrentUnread[2] = {false, false};
// The last save that returned SYS_OK moved the unread main to .crashed.
static bool gLastSaveKeptCrashed = false;

static bool ops_valid(const config_fs_ops_t* ops) {
  return ops != NULL && ops->exists != NULL && ops->remove != NULL && ops->rename != NULL &&
         ops->write_all != NULL && ops->read_all != NULL;
}

/* ======================================================== parse helpers */

// Parses a read result into out/st: content -> parser, missing/empty -> the
// parser's "missing or empty", too large / failed -> fallback with reason.
// out is a config_system_t* or a config_tag_list_t* (empty) by f->kind.
static void parse_read_result(const file_desc_t* f, config_read_t r, const char* text, size_t len,
                              const char* reason, bool forSave, void* out, config_status_t* st) {
  if (r == CONFIG_READ_OK || r == CONFIG_READ_MISSING) {
    if (r == CONFIG_READ_MISSING) {
      text = NULL;
      len = 0;
    }
    if (f->kind == KIND_SYSTEM) {
      config_system_t* sys = (config_system_t*)out;
      if (forSave) {
        (void)config_parse_system_for_save(text, len, sys, st);  // only fails on NULL args
      } else {
        (void)config_parse_system(text, len, sys, st);
      }
    } else {
      (void)config_parse_tags(text, len, (config_tag_list_t*)out, st);
    }
    return;
  }
  if (r == CONFIG_READ_NO_MEMORY) st->noMemory = true;
  const char* why = (reason != NULL && reason[0] != '\0') ? reason : "not readable";
  if (f->kind == KIND_SYSTEM) {
    config_system_fallback((config_system_t*)out, st, why);
  } else {
    config_tags_fallback((config_tag_list_t*)out, st, why);
  }
}

static bool is_usable(const file_desc_t* f, const config_status_t* st) {
  config_source_t src = (f->kind == KIND_SYSTEM) ? st->systemSource : st->tagsSource;
  return src == CONFIG_SOURCE_FILE;
}

// Reads and parses one file into out/st (st reset by the caller) with the
// fault hook silenced: the caller decides which faults reach the real
// status (and through it the hook). *usable: loaded without a file-level
// fault. Returns the read result.
static config_read_t load_candidate(const config_fs_ops_t* ops, const file_desc_t* f,
                                    const char* path, bool forSave, void* out,
                                    config_status_t* st, bool* usable) {
  char* text = NULL;
  size_t len = 0;
  char reason[REASON_LEN];
  reason[0] = '\0';
  config_read_t r = ops->read_all(path, f->maxBytes, &text, &len, reason, sizeof(reason));
  reason[sizeof(reason) - 1] = '\0';
  if (r == CONFIG_READ_OK && text == NULL) r = CONFIG_READ_MISSING;

  config_fault_hook_t hook = config_get_fault_hook();
  config_set_fault_hook(NULL);
  parse_read_result(f, r, text, len, reason, forSave, out, st);
  config_set_fault_hook(hook);

  free(text);
  *usable = is_usable(f, st);
  return r;
}

/* ======================================================== fault helpers */

// Outcome suffixes the parser appends; they describe what the LOADER did
// with the file, so they are replaced when the outcome differs.
// Must cover every ending config_parse.cpp produces (test_reject_text_* in
// test_config_store pin the resulting rejection texts). Exceptions: faults
// that state no outcome (the value is kept, e.g. the wifi.password length
// fault) read correctly as rejections, and boot-only faults (the wifi.ssid
// station-off fault) never reach a save rejection.
static const char* const kOutcomeSuffixes[] = {", defaults used", ", default used", ", 0 tags",
                                               ", rest skipped", ", skipped"};

static void strip_outcome(char* msg) {
  size_t n = strlen(msg);
  for (size_t i = 0; i < sizeof(kOutcomeSuffixes) / sizeof(kOutcomeSuffixes[0]); i++) {
    size_t s = strlen(kOutcomeSuffixes[i]);
    if (n >= s && strcmp(msg + n - s, kOutcomeSuffixes[i]) == 0) {
      msg[n - s] = '\0';
      return;
    }
  }
}

// Appends src's faults to dst as if they were recorded there (hook called per
// stored fault, file-level faults kept when dst is full, unstored ones
// counted). backupUsed: only src's file-level faults, reworded
// "<file>: <reason>, backup used" (src was the unusable main file; its
// field/tag faults describe content that is not used).
static void merge_faults(config_status_t* dst, const config_status_t* src, bool backupUsed) {
  uint8_t n = src->faultCount > CONFIG_MAX_FAULTS ? CONFIG_MAX_FAULTS : src->faultCount;
  for (uint8_t i = 0; i < n; i++) {
    char msg[CONFIG_FAULT_MSG_LEN];
    memcpy(msg, src->faults[i], CONFIG_FAULT_MSG_LEN);
    msg[CONFIG_FAULT_MSG_LEN - 1] = '\0';
    if (config_fault_is_file_level(msg)) {
      if (backupUsed) {
        strip_outcome(msg);
        config_status_add_file_fault(dst, "%s, backup used", msg);
      } else {
        config_status_add_file_fault(dst, "%s", msg);
      }
    } else if (!backupUsed) {
      config_status_add_fault(dst, "%s", msg);
    }
  }
  if (!backupUsed && src->faultTotal > n) {
    uint32_t total = (uint32_t)dst->faultTotal + (uint32_t)(src->faultTotal - n);
    dst->faultTotal = total > UINT16_MAX ? UINT16_MAX : (uint16_t)total;
  }
}

/* ================================================================== boot */

static void take_result(const file_desc_t* f, config_status_t* st, const config_status_t* c,
                        bool fromBackup) {
  if (c->noMemory) st->noMemory = true;
  if (f->kind == KIND_SYSTEM) {
    st->systemSource = c->systemSource;
    st->systemFromBackup = fromBackup;
  } else {
    st->tagsSource = c->tagsSource;
    st->tagsLoaded = c->tagsLoaded;
    st->tagsSkipped = c->tagsSkipped;
    st->tagsFromBackup = fromBackup;
  }
}

static void load_file(const config_fs_ops_t* ops, const file_desc_t* f, void* out,
                      config_status_t* st) {
  // A leftover .tmp is an interrupted save: never trusted, never loaded.
  if (ops->exists(f->tmp)) (void)ops->remove(f->tmp);

  config_status_reset(&gCandMain);
  bool mainOk = false;
  (void)load_candidate(ops, f, f->path, false, out, &gCandMain, &mainOk);
  if (mainOk) {
    take_result(f, st, &gCandMain, false);
    merge_faults(st, &gCandMain, false);
    return;
  }

  // Main unusable: its fallback left out at defaults / empty.
  config_status_reset(&gCandBak);
  bool bakOk = false;
  config_read_t rb = load_candidate(ops, f, f->bak, false, out, &gCandBak, &bakOk);
  // A memory failure of either candidate is reported, whichever is used.
  if (gCandMain.noMemory || gCandBak.noMemory) st->noMemory = true;
  if (bakOk) {
    take_result(f, st, &gCandBak, true);
    merge_faults(st, &gCandMain, true);   // "<file>: <reason>, backup used"
    merge_faults(st, &gCandBak, false);   // field/tag faults of the backup
    return;
  }

  // Neither usable: defaults / 0 tags, reported like before ISS-002.
  if (f->kind == KIND_SYSTEM) {
    config_system_defaults((config_system_t*)out);
  } else {
    config_tag_list_free((config_tag_list_t*)out);
  }
  take_result(f, st, &gCandMain, false);
  merge_faults(st, &gCandMain, false);
  if (rb != CONFIG_READ_MISSING) {
    config_status_add_file_fault(st, "%s: backup unusable too", f->name);
  }
}

void config_store_load_system(const config_fs_ops_t* ops, config_system_t* out,
                              config_status_t* status) {
  if (out == NULL || status == NULL) return;
  if (!ops_valid(ops)) {
    config_system_fallback(out, status, "no filesystem access");
    return;
  }
  load_file(ops, &kSystemFile, out, status);
}

void config_store_load_tags(const config_fs_ops_t* ops, config_tag_list_t* out,
                            config_status_t* status) {
  if (out == NULL || status == NULL) return;
  out->tags = NULL;
  out->count = 0;
  if (!ops_valid(ops)) {
    config_tags_fallback(out, status, "no filesystem access");
    return;
  }
  load_file(ops, &kTagsFile, out, status);
}

/* ========================================================= defaults boot */

void config_store_load_defaults_boot(config_system_t* sys, config_tag_list_t* tags,
                                     config_status_t* status) {
  config_store_set_current_unread(true);
  if (sys != NULL) {
    config_system_fallback(sys, status, CONFIG_DEFAULTS_BOOT_REASON);
    sys->wifi.ssid[0] = '\0';  // no station: hotspot only (ADR 0022)
  }
  if (tags != NULL) {
    config_tags_fallback(tags, status, CONFIG_DEFAULTS_BOOT_REASON);
    if (status != NULL) status->tagsSkipped = 0;
  }
}

void config_store_set_current_unread(bool on) {
  gCurrentUnread[KIND_SYSTEM] = on;
  gCurrentUnread[KIND_TAGS] = on;
}

bool config_store_last_save_kept_crashed(void) { return gLastSaveKeptCrashed; }

/* ================================================================== save */

// The parser's outcome suffixes are wrong for a rejected save (nothing was
// used or skipped: nothing was saved); the caller reports "not saved".
static void reword_rejected(config_status_t* result) {
  uint8_t n = result->faultCount > CONFIG_MAX_FAULTS ? CONFIG_MAX_FAULTS : result->faultCount;
  for (uint8_t i = 0; i < n; i++) {
    result->faults[i][CONFIG_FAULT_MSG_LEN - 1] = '\0';
    strip_outcome(result->faults[i]);
  }
}

static sys_status_t reject(const config_fs_ops_t* ops, const file_desc_t* f,
                           config_status_t* result) {
  reword_rejected(result);
  (void)ops->remove(f->tmp);
  return SYS_ERR_INVALID_PARAM;
}

// Not enough memory to judge a file: nothing is changed (only .tmp removed).
// noteFault: add "<file>: save failed, not enough memory" (the parser's own
// "not enough memory to parse" reason may already be in result).
static sys_status_t no_memory(const config_fs_ops_t* ops, const file_desc_t* f,
                              config_status_t* result, bool noteFault) {
  reword_rejected(result);
  if (noteFault) config_status_add_file_fault(result, "%s: save failed, not enough memory", f->name);
  result->noMemory = true;
  (void)ops->remove(f->tmp);
  return SYS_ERR_NO_MEMORY;
}

static sys_status_t storage_fail(const config_fs_ops_t* ops, const file_desc_t* f,
                                 config_status_t* result, const char* what) {
  config_status_add_file_fault(result, "%s: save failed, %s", f->name, what);
  (void)ops->remove(f->tmp);  // best effort; boot removes it too
  return SYS_ERR_FAIL;
}

// Steps 2-4 once f->tmp holds the new content. expect/expectLen: the bytes
// that were written (system) for a read-back check, NULL if unknown (tags).
static sys_status_t validate_and_swap(const config_fs_ops_t* ops, const file_desc_t* f,
                                      const char* expect, size_t expectLen,
                                      config_status_t* result) {
  // 2. Read back and validate strictly.
  char* text = NULL;
  size_t len = 0;
  char reason[REASON_LEN];
  reason[0] = '\0';
  config_read_t r = ops->read_all(f->tmp, f->maxBytes, &text, &len, reason, sizeof(reason));
  reason[sizeof(reason) - 1] = '\0';
  if (r == CONFIG_READ_OK && text == NULL) r = CONFIG_READ_MISSING;
  if (r == CONFIG_READ_FAILED) {
    free(text);
    return storage_fail(ops, f, result, "temp file not readable");
  }
  if (r == CONFIG_READ_NO_MEMORY) {
    free(text);
    return no_memory(ops, f, result, true);
  }
  if (expect != NULL &&
      (r != CONFIG_READ_OK || len != expectLen || memcmp(text, expect, len) != 0)) {
    free(text);
    return storage_fail(ops, f, result, "temp file differs");
  }

  config_tag_list_t list = {NULL, 0};
  void* out = (f->kind == KIND_SYSTEM) ? (void*)&gScratchSystem : (void*)&list;
  parse_read_result(f, r, text, len, reason, true, out, result);
  free(text);
  config_tag_list_free(&list);
  // Out of memory says nothing about the content: not a rejection.
  if (result->noMemory) return no_memory(ops, f, result, false);
  if (config_has_faults(result)) return reject(ops, f, result);

  // 3. The current main becomes the backup only if it is usable; otherwise
  //    the existing .bak stays the last good file.
  bool mainOk = false;
  bool movedAside = false;
  if (gCurrentUnread[f->kind]) {
    // Defaults boot (ADR 0022): main may be what crashed the gateway, so it
    // is not parsed, and as the prime suspect it must not become the backup
    // either. It may also be good (the crash came from the other file), so
    // it is kept as <file>.crashed (one generation, never loaded) for USB
    // recovery; .bak stays.
    if (ops->exists(f->path)) {
      if (!ops->remove(f->crashed)) {
        return storage_fail(ops, f, result, "cannot remove old .crashed");
      }
      if (!ops->rename(f->path, f->crashed)) {
        return storage_fail(ops, f, result, "cannot move file aside");
      }
      movedAside = true;
    }
  } else {
    config_status_reset(&gCandMain);
    config_read_t rm = load_candidate(ops, f, f->path, false, out, &gCandMain, &mainOk);
    config_tag_list_free(&list);
    // Not readable (I/O error, no memory for the buffer) says nothing about its
    // content: do not delete a possibly good file, give up instead.
    if (rm == CONFIG_READ_FAILED) return storage_fail(ops, f, result, "cannot read current file");
    // Same for memory: a main file that did not fit is not corrupt. Deleting
    // it would leave an older .bak as the only copy (review of 5ffc3a5).
    if (gCandMain.noMemory) return no_memory(ops, f, result, true);
  }
  bool movedToBak = false;
  if (mainOk) {
    if (!ops->remove(f->bak)) return storage_fail(ops, f, result, "cannot remove old backup");
    if (!ops->rename(f->path, f->bak)) {
      return storage_fail(ops, f, result, "cannot move file to backup");
    }
    movedToBak = true;
  } else if (!movedAside && ops->exists(f->path)) {
    // Present but unusable (corrupt, unreadable): rename must not need to
    // overwrite it, and it must not replace the good .bak.
    if (!ops->remove(f->path)) return storage_fail(ops, f, result, "cannot remove bad file");
  }

  // 4. Swap in.
  if (!ops->rename(f->tmp, f->path)) {
    if (movedToBak) (void)ops->rename(f->bak, f->path);  // put the old file back
    if (movedAside) (void)ops->rename(f->crashed, f->path);
    return storage_fail(ops, f, result, "cannot rename temp file");
  }
  gLastSaveKeptCrashed = movedAside;
  gCurrentUnread[f->kind] = false;  // main is now this boot's validated file
  return SYS_OK;
}

sys_status_t config_store_save_system(const config_fs_ops_t* ops, const char* text, size_t len,
                                      config_status_t* result) {
  gLastSaveKeptCrashed = false;
  if (result == NULL) return SYS_ERR_INVALID_PARAM;
  config_status_reset(result);

  // Save faults are returned to the caller, not logged as boot faults.
  config_fault_hook_t hook = config_get_fault_hook();
  config_set_fault_hook(NULL);

  sys_status_t rc;
  if (!ops_valid(ops)) {
    config_status_add_file_fault(result, "system_config.json: save failed, no filesystem");
    rc = SYS_ERR_FAIL;
  } else if (text == NULL || len == 0) {
    config_status_add_file_fault(result, "system_config.json: missing or empty");
    rc = SYS_ERR_INVALID_PARAM;
  } else if (len > CONFIG_SYSTEM_MAX_BYTES) {
    config_status_add_file_fault(result, "system_config.json: larger than %lu bytes",
                                 (unsigned long)CONFIG_SYSTEM_MAX_BYTES);
    rc = SYS_ERR_INVALID_PARAM;
  } else if (!ops->write_all(kSystemFile.tmp, text, len)) {
    rc = storage_fail(ops, &kSystemFile, result, "cannot write temp file");
  } else {
    rc = validate_and_swap(ops, &kSystemFile, text, len, result);
  }

  config_set_fault_hook(hook);
  return rc;
}

sys_status_t config_store_commit_tags(const config_fs_ops_t* ops, config_status_t* result) {
  gLastSaveKeptCrashed = false;
  if (result == NULL) return SYS_ERR_INVALID_PARAM;
  config_status_reset(result);

  config_fault_hook_t hook = config_get_fault_hook();
  config_set_fault_hook(NULL);

  sys_status_t rc;
  if (!ops_valid(ops)) {
    config_status_add_file_fault(result, "tag_config.json: save failed, no filesystem");
    rc = SYS_ERR_FAIL;
  } else {
    rc = validate_and_swap(ops, &kTagsFile, NULL, 0, result);
  }

  config_set_fault_hook(hook);
  return rc;
}

void config_store_discard_tags(const config_fs_ops_t* ops) {
  if (!ops_valid(ops)) return;
  if (ops->exists(kTagsFile.tmp)) (void)ops->remove(kTagsFile.tmp);
}

/* ============================================================ legacy files */

config_legacy_t config_store_remove_legacy(const config_fs_ops_t* ops) {
  if (!ops_valid(ops)) return CONFIG_LEGACY_NONE;
  if (!ops->exists(CONFIG_LEGACY_PORTAL_PATH)) return CONFIG_LEGACY_NONE;
  return ops->remove(CONFIG_LEGACY_PORTAL_PATH) ? CONFIG_LEGACY_REMOVED : CONFIG_LEGACY_FAILED;
}

/* ===================================================== tag upload tracking */

void config_tags_upload_start(config_tags_upload_t* u) {
  if (u == NULL) return;
  memset(u, 0, sizeof(*u));
  u->active = true;
}

sys_status_t config_tags_upload_accept(config_tags_upload_t* u, size_t len) {
  if (u == NULL) return SYS_ERR_INVALID_PARAM;
  if (!u->active) return SYS_ERR_INVALID_STATE;
  if (u->tooLarge) return SYS_ERR_INVALID_PARAM;
  if (u->writeFailed) return SYS_ERR_FAIL;
  if (u->bytes > CONFIG_TAGS_MAX_BYTES || len > CONFIG_TAGS_MAX_BYTES - u->bytes) {
    u->tooLarge = true;
    return SYS_ERR_INVALID_PARAM;
  }
  return SYS_OK;
}

void config_tags_upload_wrote(config_tags_upload_t* u, size_t asked, size_t written) {
  if (u == NULL || !u->active) return;
  u->bytes += written < asked ? written : asked;
  if (written != asked) u->writeFailed = true;
}

sys_status_t config_tags_upload_finish(config_tags_upload_t* u, config_status_t* result) {
  if (result == NULL) return SYS_ERR_INVALID_PARAM;
  config_status_reset(result);

  // Like the saves: the reason goes to the caller, not to the boot-fault log.
  config_fault_hook_t hook = config_get_fault_hook();
  config_set_fault_hook(NULL);

  sys_status_t rc = SYS_OK;
  if (u == NULL || !u->active) {
    config_status_add_file_fault(result, "tag_config.json: save failed, no upload started");
    rc = SYS_ERR_INVALID_STATE;
  } else {
    u->active = false;
    if (u->tooLarge) {
      config_status_add_file_fault(result, "tag_config.json: larger than %lu bytes",
                                   (unsigned long)CONFIG_TAGS_MAX_BYTES);
      rc = SYS_ERR_INVALID_PARAM;
    } else if (u->writeFailed) {
      config_status_add_file_fault(result, "tag_config.json: save failed, cannot write temp file");
      rc = SYS_ERR_FAIL;
    }
  }

  config_set_fault_hook(hook);
  return rc;
}

sys_status_t config_tags_upload_abort(config_tags_upload_t* u) {
  if (u == NULL || !u->active) return SYS_ERR_INVALID_STATE;
  u->active = false;
  return SYS_OK;
}

/* ============================================================= save lock */

// Age of the upload's last activity. The subtraction is done unsigned
// (correct across a wrap of the millisecond counter) and read as signed: a
// negative age means `now` is older than the last activity (a racing
// timestamp), which is never stale.
static int32_t upload_age(const config_save_lock_t* l, uint32_t nowMs) {
  return (int32_t)(nowMs - l->lastActivityMs);
}

static bool upload_stale(const config_save_lock_t* l, uint32_t nowMs) {
  int32_t age = upload_age(l, nowMs);
  return l->owner == CONFIG_LOCK_UPLOAD && !l->inCall && age >= 0 &&
         (uint32_t)age >= CONFIG_UPLOAD_STALE_MS;
}

sys_status_t config_lock_take(config_save_lock_t* l, config_lock_owner_t who, uint32_t nowMs,
                              uint32_t* uploadId, bool* reclaimed) {
  if (l == NULL || reclaimed == NULL) return SYS_ERR_INVALID_PARAM;
  if (who != CONFIG_LOCK_SAVE && who != CONFIG_LOCK_UPLOAD) return SYS_ERR_INVALID_PARAM;
  if (who == CONFIG_LOCK_UPLOAD && uploadId == NULL) return SYS_ERR_INVALID_PARAM;
  *reclaimed = false;

  if (l->owner != CONFIG_LOCK_FREE) {
    if (!upload_stale(l, nowMs)) {
      // A negative age is also what an upload idle for more than 2^31 ms
      // (~24.8 days) looks like. Re-anchor it to now so it becomes
      // reclaimable CONFIG_UPLOAD_STALE_MS later instead of only after the
      // counter has moved on another ~24.8 days.
      if (l->owner == CONFIG_LOCK_UPLOAD && !l->inCall && upload_age(l, nowMs) < 0) {
        l->lastActivityMs = nowMs;
      }
      return SYS_ERR_BUSY;
    }
    // Abandoned upload: its id stops working (owner/uploadId change below,
    // and its bookkeeping is closed).
    *reclaimed = true;
    (void)config_tags_upload_abort(&l->upload);
  }

  l->owner = who;
  l->inCall = false;
  if (who == CONFIG_LOCK_UPLOAD) {
    l->nextId++;
    if (l->nextId == 0) l->nextId = 1;  // 0 is never a valid id
    l->uploadId = l->nextId;
    l->lastActivityMs = nowMs;
    l->inCall = true;  // the begin itself is a call
    config_tags_upload_start(&l->upload);
    *uploadId = l->uploadId;
  }
  return SYS_OK;
}

void config_lock_release(config_save_lock_t* l) {
  if (l == NULL) return;
  l->owner = CONFIG_LOCK_FREE;
  l->inCall = false;
}

sys_status_t config_lock_enter_upload(config_save_lock_t* l, uint32_t uploadId, uint32_t nowMs) {
  if (l == NULL || uploadId == 0) return SYS_ERR_INVALID_STATE;
  if (l->owner != CONFIG_LOCK_UPLOAD || l->uploadId != uploadId) return SYS_ERR_INVALID_STATE;
  if (l->inCall) return SYS_ERR_BUSY;
  l->inCall = true;
  l->lastActivityMs = nowMs;
  return SYS_OK;
}

void config_lock_leave_upload(config_save_lock_t* l, uint32_t uploadId, uint32_t nowMs,
                              bool endUpload) {
  // A leave for another (older) upload never touches the current one.
  if (l == NULL || l->owner != CONFIG_LOCK_UPLOAD || l->uploadId != uploadId) return;
  l->inCall = false;
  l->lastActivityMs = nowMs;
  if (endUpload) {
    (void)config_tags_upload_abort(&l->upload);  // no-op if already finished
    l->owner = CONFIG_LOCK_FREE;
  }
}
