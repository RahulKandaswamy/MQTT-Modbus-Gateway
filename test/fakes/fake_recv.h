// Scripted socket + clock for the bounded receive loop (web_recv.h) in host
// tests. A script is a list of steps, consumed one per recv() call:
//   FR_DATA     delivers its bytes (split over several calls if the caller
//               asks for less than the rest of the step)
//   FR_TIMEOUT  returns WEB_RECV_IO_TIMEOUT
//   FR_CLOSED   returns 0 (peer closed)
//   FR_FAIL     returns WEB_RECV_IO_FAIL
//   FR_RAW      returns `raw` as is (e.g. a bogus count)
// Each step advances the fake clock by advanceMs when it is consumed (a
// data step: on its last byte). Past the end of the script recv() returns 0
// and counts the call in overCalls.
// Header-only; one instance (gFakeRecv) per test executable.
#ifndef FAKE_RECV_H
#define FAKE_RECV_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "web_recv.h"

typedef enum { FR_DATA = 0, FR_TIMEOUT, FR_CLOSED, FR_FAIL, FR_RAW } fake_recv_kind_t;

typedef struct {
  fake_recv_kind_t kind;
  const char* data;  // FR_DATA (len bytes)
  size_t len;
  uint32_t advanceMs;
  int raw;  // FR_RAW
} fake_recv_step_t;

#define FAKE_RECV_MAX_STEPS 64

typedef struct {
  fake_recv_step_t steps[FAKE_RECV_MAX_STEPS];
  size_t count;
  size_t pos;
  size_t offset;  // bytes of steps[pos] already delivered
  uint32_t nowMs;
  int calls;
  int overCalls;
  size_t largestAsk;
} fake_recv_t;

static fake_recv_t gFakeRecv;

static inline void fake_recv_reset(uint32_t startMs) {
  memset(&gFakeRecv, 0, sizeof(gFakeRecv));
  gFakeRecv.nowMs = startMs;
}

static inline void fake_recv_push(fake_recv_kind_t kind, const char* data, size_t len,
                                  uint32_t advanceMs, int raw) {
  if (gFakeRecv.count >= FAKE_RECV_MAX_STEPS) return;
  fake_recv_step_t* s = &gFakeRecv.steps[gFakeRecv.count++];
  s->kind = kind;
  s->data = data;
  s->len = len;
  s->advanceMs = advanceMs;
  s->raw = raw;
}

static inline void fake_recv_data(const char* s, uint32_t advanceMs) {
  fake_recv_push(FR_DATA, s, strlen(s), advanceMs, 0);
}
static inline void fake_recv_timeout(uint32_t advanceMs) {
  fake_recv_push(FR_TIMEOUT, NULL, 0, advanceMs, 0);
}
static inline void fake_recv_closed(void) { fake_recv_push(FR_CLOSED, NULL, 0, 0, 0); }
static inline void fake_recv_fail(void) { fake_recv_push(FR_FAIL, NULL, 0, 0, 0); }
static inline void fake_recv_raw(int raw) { fake_recv_push(FR_RAW, NULL, 0, 0, raw); }

static inline int fake_recv_fn(void* ctx, char* buf, size_t len) {
  (void)ctx;
  gFakeRecv.calls++;
  if (len > gFakeRecv.largestAsk) gFakeRecv.largestAsk = len;
  if (gFakeRecv.pos >= gFakeRecv.count) {
    gFakeRecv.overCalls++;
    return 0;
  }
  fake_recv_step_t* s = &gFakeRecv.steps[gFakeRecv.pos];
  switch (s->kind) {
    case FR_DATA: {
      size_t rest = s->len - gFakeRecv.offset;
      size_t n = (len < rest) ? len : rest;
      memcpy(buf, s->data + gFakeRecv.offset, n);
      gFakeRecv.offset += n;
      if (gFakeRecv.offset == s->len) {
        gFakeRecv.nowMs += s->advanceMs;
        gFakeRecv.pos++;
        gFakeRecv.offset = 0;
      }
      return (int)n;
    }
    case FR_TIMEOUT:
      gFakeRecv.nowMs += s->advanceMs;
      gFakeRecv.pos++;
      return WEB_RECV_IO_TIMEOUT;
    case FR_CLOSED:
      gFakeRecv.pos++;
      return 0;
    case FR_FAIL:
      gFakeRecv.pos++;
      return WEB_RECV_IO_FAIL;
    case FR_RAW:
    default:
      gFakeRecv.pos++;
      return s->raw;
  }
}

static inline uint32_t fake_recv_clock(void* ctx) {
  (void)ctx;
  return gFakeRecv.nowMs;
}

// A web_recv_t on the fake socket with the firmware's limits.
static inline void fake_recv_begin(web_recv_t* r) {
  web_recv_init(r, fake_recv_fn, NULL, fake_recv_clock, NULL, WEB_RECV_BODY_DEADLINE_MS,
                WEB_RECV_MAX_CONSECUTIVE_TIMEOUTS);
}

#endif
