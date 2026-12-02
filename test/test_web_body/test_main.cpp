// Host-side unit tests for the request body decisions of the web server
// (ISS-034): read / refuse / reply without reading, and when to close the
// connection so httpd never drains an unread body (unbounded for a trickle).
// Run with:  pio test -e native -f test_web_body

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <unity.h>

#include "web_body.h"

void setUp(void) {}
void tearDown(void) {}

#define KEEP_MAX 16384u

static const size_t kLens[] = {0, 1, 2, 127, 128, WEB_BODY_IGNORED_MAX - 1, WEB_BODY_IGNORED_MAX,
                               WEB_BODY_IGNORED_MAX + 1, KEEP_MAX - 1, KEEP_MAX, KEEP_MAX + 1,
                               (size_t)0xFFFFFFFFu};
#define N_LENS (sizeof(kLens) / sizeof(kLens[0]))

static const web_body_mode_t kModes[] = {WEB_BODY_REFUSE, WEB_BODY_IGNORE, WEB_BODY_KEEP};
#define N_MODES (sizeof(kModes) / sizeof(kModes[0]))

// ------------------------------------------------------------------- plan

void test_refuse_never_reads(void) {
  for (size_t i = 0; i < N_LENS; i++) {
    TEST_ASSERT_EQUAL(WEB_BODY_ACT_REPLY_NO_READ, web_body_plan(WEB_BODY_REFUSE, kLens[i], KEEP_MAX));
  }
}

void test_ignore_reads_up_to_the_ignored_max(void) {
  TEST_ASSERT_EQUAL(WEB_BODY_ACT_READ, web_body_plan(WEB_BODY_IGNORE, 0, 0));
  TEST_ASSERT_EQUAL(WEB_BODY_ACT_READ, web_body_plan(WEB_BODY_IGNORE, 2, 0));
  TEST_ASSERT_EQUAL(WEB_BODY_ACT_READ, web_body_plan(WEB_BODY_IGNORE, WEB_BODY_IGNORED_MAX, 0));
  TEST_ASSERT_EQUAL(WEB_BODY_ACT_TOO_LARGE,
                    web_body_plan(WEB_BODY_IGNORE, WEB_BODY_IGNORED_MAX + 1, 0));
}

void test_ignore_does_not_use_max_bytes(void) {
  TEST_ASSERT_EQUAL(WEB_BODY_ACT_TOO_LARGE, web_body_plan(WEB_BODY_IGNORE, 2000, KEEP_MAX));
  TEST_ASSERT_EQUAL(WEB_BODY_ACT_READ, web_body_plan(WEB_BODY_IGNORE, 10, 0));
}

void test_keep_reads_up_to_max_bytes(void) {
  TEST_ASSERT_EQUAL(WEB_BODY_ACT_READ, web_body_plan(WEB_BODY_KEEP, 0, KEEP_MAX));
  TEST_ASSERT_EQUAL(WEB_BODY_ACT_READ, web_body_plan(WEB_BODY_KEEP, KEEP_MAX, KEEP_MAX));
  TEST_ASSERT_EQUAL(WEB_BODY_ACT_TOO_LARGE, web_body_plan(WEB_BODY_KEEP, KEEP_MAX + 1, KEEP_MAX));
  TEST_ASSERT_EQUAL(WEB_BODY_ACT_TOO_LARGE,
                    web_body_plan(WEB_BODY_KEEP, (size_t)0xFFFFFFFFu, KEEP_MAX));
  TEST_ASSERT_EQUAL(WEB_BODY_ACT_READ, web_body_plan(WEB_BODY_KEEP, 0, 0));
  TEST_ASSERT_EQUAL(WEB_BODY_ACT_TOO_LARGE, web_body_plan(WEB_BODY_KEEP, 1, 0));
}

void test_unknown_mode_never_reads(void) {
  TEST_ASSERT_EQUAL(WEB_BODY_ACT_TOO_LARGE, web_body_plan((web_body_mode_t)42, 0, KEEP_MAX));
}

// ------------------------------------------------------------ close rule

void test_close_after_reply_when_bytes_are_unread(void) {
  TEST_ASSERT_FALSE(web_body_close_after_reply(0, 0));
  TEST_ASSERT_TRUE(web_body_close_after_reply(1, 0));
  TEST_ASSERT_TRUE(web_body_close_after_reply(100, 99));
  TEST_ASSERT_FALSE(web_body_close_after_reply(100, 100));
  TEST_ASSERT_TRUE(web_body_close_after_reply((size_t)0xFFFFFFFFu, 0));
}

void test_auth_401_closes_only_with_a_body(void) {
  // The 401 reads nothing: a request with a body is closed, a GET is kept.
  TEST_ASSERT_FALSE(web_body_close_after_reply(0, 0));
  TEST_ASSERT_TRUE(web_body_close_after_reply(5, 0));
  TEST_ASSERT_TRUE(web_body_close_after_reply(KEEP_MAX + 1, 0));
}

// ------------------------------------------------------------- recv result

void test_recv_ok_proceeds_without_reply(void) {
  char out[64] = "keep";
  int code = -1;
  TEST_ASSERT_TRUE(web_body_recv_done(WEB_RECV_OK, out, sizeof(out), &code));
  TEST_ASSERT_EQUAL(0, code);
  TEST_ASSERT_EQUAL_STRING("keep", out);
}

void test_recv_failures_close_with_their_reply(void) {
  char out[96];
  int code = -1;
  TEST_ASSERT_FALSE(web_body_recv_done(WEB_RECV_TIMEOUT, out, sizeof(out), &code));
  TEST_ASSERT_EQUAL(408, code);
  TEST_ASSERT_NOT_NULL(strstr(out, "not received in time"));
  TEST_ASSERT_FALSE(web_body_recv_done(WEB_RECV_DEADLINE, out, sizeof(out), &code));
  TEST_ASSERT_EQUAL(408, code);
  TEST_ASSERT_FALSE(web_body_recv_done(WEB_RECV_FAIL, out, sizeof(out), &code));
  TEST_ASSERT_EQUAL(400, code);
  TEST_ASSERT_FALSE(web_body_recv_done(WEB_RECV_CLOSED, out, sizeof(out), &code));
  TEST_ASSERT_EQUAL(0, code);  // nobody to answer
  TEST_ASSERT_FALSE(web_body_recv_done(WEB_RECV_SINK_ERROR, out, sizeof(out), &code));
  TEST_ASSERT_EQUAL(0, code);
  TEST_ASSERT_FALSE(web_body_recv_done(WEB_RECV_TIMEOUT, NULL, 0, NULL));  // no crash
}

// --------------------------------------------------------------- invariant

// The adapter as web_server.cpp drives it: READ reads every byte when the
// receive loop succeeds, the other actions read nothing. Whatever the
// combination, the connection is kept (ESP_OK) only if no byte is unread.
void test_connection_kept_only_when_the_whole_body_was_read(void) {
  const web_recv_result_t results[] = {WEB_RECV_OK,       WEB_RECV_CLOSED, WEB_RECV_TIMEOUT,
                                       WEB_RECV_DEADLINE, WEB_RECV_FAIL,   WEB_RECV_SINK_ERROR};
  for (size_t m = 0; m < N_MODES; m++) {
    for (size_t l = 0; l < N_LENS; l++) {
      size_t len = kLens[l];
      web_body_action_t act = web_body_plan(kModes[m], len, KEEP_MAX);
      for (size_t r = 0; r < sizeof(results) / sizeof(results[0]); r++) {
        bool keep;
        size_t read;
        if (act == WEB_BODY_ACT_READ) {
          bool ok = web_body_recv_done(results[r], NULL, 0, NULL);
          read = ok ? len : (len > 0 ? len - 1 : 0);  // a failure leaves bytes unread
          keep = ok && !web_body_close_after_reply(len, read);
          if (!ok && len == 0) continue;  // web_recv never fails a 0-byte body
        } else if (act == WEB_BODY_ACT_REPLY_NO_READ) {
          read = 0;
          keep = !web_body_close_after_reply(len, 0);
        } else {
          read = 0;
          keep = false;  // 413 always closes
        }
        if (keep) TEST_ASSERT_EQUAL(len, read);
      }
    }
  }
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_refuse_never_reads);
  RUN_TEST(test_ignore_reads_up_to_the_ignored_max);
  RUN_TEST(test_ignore_does_not_use_max_bytes);
  RUN_TEST(test_keep_reads_up_to_max_bytes);
  RUN_TEST(test_unknown_mode_never_reads);
  RUN_TEST(test_close_after_reply_when_bytes_are_unread);
  RUN_TEST(test_auth_401_closes_only_with_a_body);
  RUN_TEST(test_recv_ok_proceeds_without_reply);
  RUN_TEST(test_recv_failures_close_with_their_reply);
  RUN_TEST(test_connection_kept_only_when_the_whole_body_was_read);
  return UNITY_END();
}
