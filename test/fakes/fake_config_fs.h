// In-memory file system implementing config_fs_ops_t (config_store.h) for
// host tests, with fault injection:
//   - crashAfter = N: the first N operations work, every later one fails
//     without effect (a power cut after N operations);
//   - failOp = k: only operation k fails (no crash);
//   - tornWriteOp = k: write_all at operation k stores half the data, then
//     the power fails (k and every later operation fail);
//   - silentTornWriteOp = k: write_all at operation k stores half the data
//     and reports success (undetected short write);
//   - noMemoryReadOp = k: read_all at operation k returns
//     CONFIG_READ_NO_MEMORY (no buffer for the file);
//   - renameOverwrites = false (default): rename fails if `to` exists, so
//     tests prove the save sequence does not rely on overwriting renames.
// Header-only; one instance (gFakeFs) per test executable.
#ifndef FAKE_CONFIG_FS_H
#define FAKE_CONFIG_FS_H

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "config_store.h"

#define FAKE_FS_MAX_FILES 16
#define FAKE_FS_PATH_LEN 48
#define FAKE_FS_LOG_LEN 1024

typedef struct {
  bool used;
  char path[FAKE_FS_PATH_LEN];
  char* data;  // malloc'd, NUL-terminated (len bytes + '\0')
  size_t len;
} fake_fs_file_t;

typedef struct {
  fake_fs_file_t files[FAKE_FS_MAX_FILES];
  int opCount;  // operations attempted since the last reset/reboot
  int crashAfter;
  bool crashed;
  int failOp;
  int tornWriteOp;
  int silentTornWriteOp;
  int noMemoryReadOp;  // read_all at this operation returns CONFIG_READ_NO_MEMORY
  bool renameOverwrites;
  char log[FAKE_FS_LOG_LEN];  // "op path;" per attempted operation
} fake_fs_t;

static fake_fs_t gFakeFs;

static inline fake_fs_file_t* fake_fs_find(const char* path) {
  for (int i = 0; i < FAKE_FS_MAX_FILES; i++) {
    if (gFakeFs.files[i].used && strcmp(gFakeFs.files[i].path, path) == 0) return &gFakeFs.files[i];
  }
  return NULL;
}

static inline void fake_fs_drop(fake_fs_file_t* f) {
  free(f->data);
  memset(f, 0, sizeof(*f));
}

// Stores a file directly (test setup; not an operation).
static inline void fake_fs_put_bytes(const char* path, const char* data, size_t len) {
  fake_fs_file_t* f = fake_fs_find(path);
  if (f == NULL) {
    for (int i = 0; i < FAKE_FS_MAX_FILES && f == NULL; i++) {
      if (!gFakeFs.files[i].used) f = &gFakeFs.files[i];
    }
    if (f == NULL) return;
    f->used = true;
    strncpy(f->path, path, FAKE_FS_PATH_LEN - 1);
    f->path[FAKE_FS_PATH_LEN - 1] = '\0';
  } else {
    free(f->data);
  }
  f->data = (char*)malloc(len + 1);
  if (len > 0) memcpy(f->data, data, len);
  f->data[len] = '\0';
  f->len = len;
}

static inline void fake_fs_put(const char* path, const char* text) {
  fake_fs_put_bytes(path, text, strlen(text));
}

// Content of a file (NUL-terminated) or NULL if it does not exist.
static inline const char* fake_fs_get(const char* path) {
  fake_fs_file_t* f = fake_fs_find(path);
  return f != NULL ? f->data : NULL;
}

static inline bool fake_fs_has(const char* path) { return fake_fs_find(path) != NULL; }

// Power back on: injection switches off, counters cleared, files kept.
static inline void fake_fs_reboot(void) {
  gFakeFs.opCount = 0;
  gFakeFs.crashAfter = -1;
  gFakeFs.crashed = false;
  gFakeFs.failOp = -1;
  gFakeFs.tornWriteOp = -1;
  gFakeFs.silentTornWriteOp = -1;
  gFakeFs.noMemoryReadOp = -1;
  gFakeFs.log[0] = '\0';
}

static inline void fake_fs_reset(void) {
  for (int i = 0; i < FAKE_FS_MAX_FILES; i++) {
    if (gFakeFs.files[i].used) fake_fs_drop(&gFakeFs.files[i]);
  }
  gFakeFs.renameOverwrites = false;
  fake_fs_reboot();
}

// Starts an operation; returns its index, or -1 if it must fail.
static inline int fake_fs_begin(const char* op, const char* path) {
  int idx = gFakeFs.opCount++;
  size_t used = strlen(gFakeFs.log);
  if (used < FAKE_FS_LOG_LEN - 1) {
    snprintf(gFakeFs.log + used, FAKE_FS_LOG_LEN - used, "%s %s;", op, path);
  }
  if (gFakeFs.crashed) return -1;
  if (gFakeFs.crashAfter >= 0 && idx >= gFakeFs.crashAfter) {
    gFakeFs.crashed = true;
    return -1;
  }
  if (idx == gFakeFs.failOp) return -1;
  return idx;
}

static inline bool fake_fs_exists(const char* path) {
  if (fake_fs_begin("exists", path) < 0) return false;
  return fake_fs_find(path) != NULL;
}

static inline bool fake_fs_remove(const char* path) {
  if (fake_fs_begin("remove", path) < 0) return false;
  fake_fs_file_t* f = fake_fs_find(path);
  if (f != NULL) fake_fs_drop(f);
  return true;
}

static inline bool fake_fs_rename(const char* from, const char* to) {
  if (fake_fs_begin("rename", from) < 0) return false;
  fake_fs_file_t* src = fake_fs_find(from);
  if (src == NULL) return false;
  fake_fs_file_t* dst = fake_fs_find(to);
  if (dst != NULL) {
    if (!gFakeFs.renameOverwrites) return false;
    fake_fs_drop(dst);
  }
  strncpy(src->path, to, FAKE_FS_PATH_LEN - 1);
  src->path[FAKE_FS_PATH_LEN - 1] = '\0';
  return true;
}

static inline bool fake_fs_write_all(const char* path, const char* data, size_t len) {
  int idx = fake_fs_begin("write", path);
  if (idx < 0) return false;
  if (idx == gFakeFs.tornWriteOp) {
    fake_fs_put_bytes(path, data, len / 2);
    gFakeFs.crashed = true;
    return false;
  }
  if (idx == gFakeFs.silentTornWriteOp) {
    fake_fs_put_bytes(path, data, len / 2);
    return true;
  }
  fake_fs_put_bytes(path, data, len);
  return true;
}

static inline config_read_t fake_fs_read_all(const char* path, size_t maxBytes, char** buf,
                                             size_t* len, char* reason, size_t reasonLen) {
  *buf = NULL;
  *len = 0;
  int idx = fake_fs_begin("read", path);
  if (idx < 0) {
    snprintf(reason, reasonLen, "read error");
    return CONFIG_READ_FAILED;
  }
  if (idx == gFakeFs.noMemoryReadOp) {
    snprintf(reason, reasonLen, "not enough memory to read");
    return CONFIG_READ_NO_MEMORY;
  }
  fake_fs_file_t* f = fake_fs_find(path);
  if (f == NULL || f->len == 0) return CONFIG_READ_MISSING;
  if (f->len > maxBytes) {
    snprintf(reason, reasonLen, "larger than %lu bytes", (unsigned long)maxBytes);
    return CONFIG_READ_TOO_LARGE;
  }
  char* data = (char*)malloc(f->len + 1);
  memcpy(data, f->data, f->len + 1);
  *buf = data;
  *len = f->len;
  return CONFIG_READ_OK;
}

static const config_fs_ops_t kFakeFsOps = {fake_fs_exists, fake_fs_remove, fake_fs_rename,
                                           fake_fs_write_all, fake_fs_read_all};

#endif
