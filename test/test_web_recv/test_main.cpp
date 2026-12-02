// Host-side unit tests for the bounded request body receive loop (ISS-034):
// peer close, timeouts, the overall deadline, socket errors and the sink.
// Run with:  pio test -e native -f test_web_recv

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unity.h>

#include <ArduinoJson.h>

#include "../fakes/fake_recv.h"
#include "web_recv.h"

#define SOCK_MS (WEB_RECV_SOCKET_TIMEOUT_S * 1000u)

// ------------------------------------------------------------- recording sink
typedef struct {
  int calls;
  int finals;
  int failAt;  // 1-based call that returns false; 0 = never
  uint64_t nextIndex;
  bool indexOk;
  bool zeroLen;
  size_t lens[32];
  char data[512];
  size_t bytes;
} sink_t;

static sink_t S;

static bool rec_sink(void* ctx, uint64_t index, const uint8_t* data, size_t len, bool final) {
  TEST_ASSERT_EQUAL_PTR(&S, ctx);
  S.calls++;
  if (index != S.nextIndex) S.indexOk = false;
  if (len == 0) S.zeroLen = true;
  if (final) S.finals++;
  if (S.calls <= 32) S.lens[S.calls - 1] = len;
  if (S.failAt != 0 && S.calls >= S.failAt) return false;
  TEST_ASSERT_TRUE(S.bytes + len < sizeof(S.data));
  memcpy(S.data + S.bytes, data, len);
  S.bytes += len;
  S.nextIndex += len;
  return true;
}

static web_recv_t R;
static uint8_t BUF[256];
static size_t GOT;

void setUp(void) {
  fake_recv_reset(1000);
  memset(&S, 0, sizeof(S));
  S.indexOk = true;
  memset(BUF, 0, sizeof(BUF));
  GOT = 12345;
  fake_recv_begin(&R);
}
void tearDown(void) {}

static web_recv_result_t fill(size_t total) {
  return web_recv_body(&R, total, BUF, sizeof(BUF), NULL, NULL, &GOT);
}
static web_recv_result_t stream(size_t total, size_t bufSize) {
  return web_recv_body(&R, total, BUF, bufSize, rec_sink, &S, &GOT);
}

// ------------------------------------------------------------ complete bodies

void test_total_zero_is_ok_without_recv_or_sink(void) {
  fake_recv_data("x", 0);
  TEST_ASSERT_EQUAL(WEB_RECV_OK, stream(0, 4));
  TEST_ASSERT_EQUAL(0, gFakeRecv.calls);
  TEST_ASSERT_EQUAL(0, S.calls);
  TEST_ASSERT_EQUAL(0, GOT);
  TEST_ASSERT_EQUAL(WEB_RECV_OK, web_recv_body(&R, 0, NULL, 0, NULL, NULL, NULL));
}

void test_full_body_in_one_recv(void) {
  fake_recv_data("{\"a\":1}", 0);
  TEST_ASSERT_EQUAL(WEB_RECV_OK, fill(7));
  TEST_ASSERT_EQUAL(7, GOT);
  TEST_ASSERT_EQUAL_STRING_LEN("{\"a\":1}", (const char*)BUF, 7);
  TEST_ASSERT_EQUAL(1, gFakeRecv.calls);
  TEST_ASSERT_EQUAL(0, gFakeRecv.overCalls);
}

void test_full_body_in_many_recvs(void) {
  fake_recv_data("{\"a\"", 10);
  fake_recv_data(":", 10);
  fake_recv_data("12345}", 10);
  TEST_ASSERT_EQUAL(WEB_RECV_OK, fill(11));
  TEST_ASSERT_EQUAL(11, GOT);
  TEST_ASSERT_EQUAL_STRING_LEN("{\"a\":12345}", (const char*)BUF, 11);
  TEST_ASSERT_EQUAL(3, gFakeRecv.calls);
}

void test_never_asks_for_more_than_the_rest_of_the_body(void) {
  fake_recv_data("abcdefghij", 0);  // the socket has more than the body
  TEST_ASSERT_EQUAL(WEB_RECV_OK, fill(4));
  TEST_ASSERT_EQUAL(4, gFakeRecv.largestAsk);
  TEST_ASSERT_EQUAL(4, GOT);
}

void test_sink_gets_full_buffers_and_one_final_piece(void) {
  fake_recv_data("abc", 0);       // partial fills are collected
  fake_recv_data("defghij", 0);   // split by the 4-byte buffer
  fake_recv_data("klm", 0);
  TEST_ASSERT_EQUAL(WEB_RECV_OK, stream(13, 4));
  TEST_ASSERT_EQUAL(13, GOT);
  TEST_ASSERT_EQUAL(4, S.calls);  // 4 + 4 + 4 + 1
  TEST_ASSERT_EQUAL(4, S.lens[0]);
  TEST_ASSERT_EQUAL(4, S.lens[1]);
  TEST_ASSERT_EQUAL(4, S.lens[2]);
  TEST_ASSERT_EQUAL(1, S.lens[3]);
  TEST_ASSERT_EQUAL(1, S.finals);
  TEST_ASSERT_TRUE(S.indexOk);
  TEST_ASSERT_FALSE(S.zeroLen);
  TEST_ASSERT_EQUAL_STRING_LEN("abcdefghijklm", S.data, 13);
  TEST_ASSERT_TRUE(gFakeRecv.largestAsk <= 4);
}

void test_sink_final_on_exact_buffer_multiple(void) {
  fake_recv_data("abcdefgh", 0);
  TEST_ASSERT_EQUAL(WEB_RECV_OK, stream(8, 4));
  TEST_ASSERT_EQUAL(2, S.calls);
  TEST_ASSERT_EQUAL(1, S.finals);
  TEST_ASSERT_FALSE(S.zeroLen);  // no empty final piece
}

void test_null_sink_with_small_buffer_discards_the_body(void) {
  fake_recv_data("0123456789abcdefghij", 0);
  TEST_ASSERT_EQUAL(WEB_RECV_OK, web_recv_body(&R, 20, BUF, 3, NULL, NULL, &GOT));
  TEST_ASSERT_EQUAL(20, GOT);
  TEST_ASSERT_TRUE(gFakeRecv.largestAsk <= 3);
  TEST_ASSERT_EQUAL(0, gFakeRecv.overCalls);
}

// ------------------------------------------------------------- peer closed

void test_peer_close_at_start(void) {
  fake_recv_closed();
  TEST_ASSERT_EQUAL(WEB_RECV_CLOSED, stream(10, 4));
  TEST_ASSERT_EQUAL(0, GOT);
  TEST_ASSERT_EQUAL(0, S.calls);
  TEST_ASSERT_EQUAL(1, gFakeRecv.calls);  // ends at once, no retry
}

void test_peer_close_in_the_middle(void) {
  fake_recv_data("abcdef", 0);
  fake_recv_closed();
  fake_recv_data("ghij", 0);  // never read
  TEST_ASSERT_EQUAL(WEB_RECV_CLOSED, stream(10, 4));
  TEST_ASSERT_EQUAL(6, GOT);
  TEST_ASSERT_EQUAL(1, S.calls);  // the full first buffer only
  TEST_ASSERT_EQUAL(0, S.finals);
  TEST_ASSERT_EQUAL(3, gFakeRecv.calls);
}

void test_peer_close_just_before_the_end(void) {
  fake_recv_data("abcdefghi", 0);
  fake_recv_closed();
  TEST_ASSERT_EQUAL(WEB_RECV_CLOSED, fill(10));
  TEST_ASSERT_EQUAL(9, GOT);
}

void test_closed_is_never_retried(void) {
  // The old library loop spun on 0; here one 0 ends the body.
  fake_recv_closed();
  fake_recv_closed();
  TEST_ASSERT_EQUAL(WEB_RECV_CLOSED, fill(5));
  TEST_ASSERT_EQUAL(1, gFakeRecv.calls);
}

// ---------------------------------------------------------------- timeouts

void test_one_timeout_is_retried(void) {
  fake_recv_data("ab", 0);
  fake_recv_timeout(SOCK_MS);
  fake_recv_data("cd", 0);
  TEST_ASSERT_EQUAL(WEB_RECV_OK, fill(4));
  TEST_ASSERT_EQUAL_STRING_LEN("abcd", (const char*)BUF, 4);
}

void test_two_consecutive_timeouts_are_retried(void) {
  fake_recv_timeout(SOCK_MS);
  fake_recv_timeout(SOCK_MS);
  fake_recv_data("abcd", 0);
  TEST_ASSERT_EQUAL(WEB_RECV_OK, fill(4));
  TEST_ASSERT_EQUAL(3, gFakeRecv.calls);
}

void test_three_consecutive_timeouts_end_the_body(void) {
  TEST_ASSERT_EQUAL(3, WEB_RECV_MAX_CONSECUTIVE_TIMEOUTS);
  fake_recv_data("ab", 0);
  fake_recv_timeout(SOCK_MS);
  fake_recv_timeout(SOCK_MS);
  fake_recv_timeout(SOCK_MS);
  fake_recv_data("cd", 0);
  TEST_ASSERT_EQUAL(WEB_RECV_TIMEOUT, fill(4));
  TEST_ASSERT_EQUAL(2, GOT);
  TEST_ASSERT_EQUAL(4, gFakeRecv.calls);
}

void test_four_consecutive_timeouts_stop_at_the_third(void) {
  for (int i = 0; i < 4; i++) fake_recv_timeout(SOCK_MS);
  TEST_ASSERT_EQUAL(WEB_RECV_TIMEOUT, fill(4));
  TEST_ASSERT_EQUAL(3, gFakeRecv.calls);  // the 4th is never asked for
  TEST_ASSERT_EQUAL(0, GOT);
}

void test_progress_resets_the_timeout_count(void) {
  // 2 + 2 + 2 timeouts, each run broken by data: never 3 in a row.
  fake_recv_timeout(SOCK_MS);
  fake_recv_timeout(SOCK_MS);
  fake_recv_data("a", 0);
  fake_recv_timeout(SOCK_MS);
  fake_recv_timeout(SOCK_MS);
  fake_recv_data("b", 0);
  fake_recv_timeout(SOCK_MS);
  fake_recv_timeout(SOCK_MS);
  fake_recv_data("c", 0);
  TEST_ASSERT_EQUAL(WEB_RECV_OK, fill(3));
  TEST_ASSERT_EQUAL_STRING_LEN("abc", (const char*)BUF, 3);
}

void test_max_timeouts_zero_counts_as_one(void) {
  web_recv_init(&R, fake_recv_fn, NULL, fake_recv_clock, NULL, WEB_RECV_BODY_DEADLINE_MS, 0);
  fake_recv_timeout(SOCK_MS);
  fake_recv_data("ab", 0);
  TEST_ASSERT_EQUAL(WEB_RECV_TIMEOUT, fill(2));
  TEST_ASSERT_EQUAL(1, gFakeRecv.calls);
}

// ---------------------------------------------------------------- deadline

void test_slow_drip_hits_the_overall_deadline(void) {
  // One byte every 4.9 s never times out, but 60 s is the limit.
  static const char kBytes[] = "abcdefghijklmnopqrst";
  for (int i = 0; i < 20; i++) fake_recv_push(FR_DATA, kBytes + i, 1, 4900, 0);
  TEST_ASSERT_EQUAL(WEB_RECV_DEADLINE, fill(20));
  // 13 bytes take 63.7 s: the 13th is the last one asked for before 60 s.
  TEST_ASSERT_EQUAL(13, GOT);
  TEST_ASSERT_EQUAL(13, gFakeRecv.calls);
}

void test_deadline_is_checked_before_each_recv_not_after_completion(void) {
  // The last byte arrives after the deadline: the body is complete, OK.
  fake_recv_data("abc", WEB_RECV_BODY_DEADLINE_MS + 1000);
  TEST_ASSERT_EQUAL(WEB_RECV_OK, fill(3));
}

void test_deadline_one_ms_before_still_reads(void) {
  fake_recv_data("a", WEB_RECV_BODY_DEADLINE_MS - 1);
  fake_recv_data("b", 0);
  TEST_ASSERT_EQUAL(WEB_RECV_OK, fill(2));
}

void test_deadline_reached_exactly_stops(void) {
  fake_recv_data("a", WEB_RECV_BODY_DEADLINE_MS);
  fake_recv_data("b", 0);
  TEST_ASSERT_EQUAL(WEB_RECV_DEADLINE, fill(2));
  TEST_ASSERT_EQUAL(1, GOT);
}

void test_deadline_is_shared_by_calls_on_one_request(void) {
  fake_recv_data("abc", 40000);
  fake_recv_data("de", 25000);
  fake_recv_data("f", 0);
  TEST_ASSERT_EQUAL(WEB_RECV_OK, fill(3));
  TEST_ASSERT_EQUAL(WEB_RECV_DEADLINE, fill(3));  // 65 s since web_recv_init
  TEST_ASSERT_EQUAL(2, GOT);
}

void test_deadline_survives_clock_wrap(void) {
  fake_recv_reset(0xFFFFFFFFu - 1000u);
  fake_recv_begin(&R);
  fake_recv_data("a", 30000);  // wraps
  fake_recv_data("b", 0);
  TEST_ASSERT_EQUAL(WEB_RECV_OK, fill(2));

  fake_recv_reset(0xFFFFFFFFu - 1000u);
  fake_recv_begin(&R);
  fake_recv_data("a", WEB_RECV_BODY_DEADLINE_MS);
  fake_recv_data("b", 0);
  TEST_ASSERT_EQUAL(WEB_RECV_DEADLINE, fill(2));
}

void test_timeouts_count_toward_the_deadline(void) {
  // 2 timeouts of 5 s and 1 byte, repeated: never 3 in a row, but 60 s pass.
  static const char kBytes[] = "abcdefgh";
  for (int i = 0; i < 8; i++) {
    fake_recv_timeout(SOCK_MS);
    fake_recv_timeout(SOCK_MS);
    fake_recv_push(FR_DATA, kBytes + i, 1, 0, 0);
  }
  TEST_ASSERT_EQUAL(WEB_RECV_DEADLINE, fill(8));
  TEST_ASSERT_EQUAL(5, GOT);  // byte k is asked for at k x 10 s: the 6th at 60 s
}

// ----------------------------------------------------------- socket errors

void test_socket_fail_ends_the_body(void) {
  fake_recv_data("ab", 0);
  fake_recv_fail();
  fake_recv_data("cd", 0);
  TEST_ASSERT_EQUAL(WEB_RECV_FAIL, fill(4));
  TEST_ASSERT_EQUAL(2, GOT);
  TEST_ASSERT_EQUAL(2, gFakeRecv.calls);
}

void test_other_negative_codes_are_fail(void) {
  fake_recv_raw(-2);  // HTTPD_SOCK_ERR_INVALID
  TEST_ASSERT_EQUAL(WEB_RECV_FAIL, fill(4));
}

void test_more_bytes_than_asked_is_fail(void) {
  fake_recv_raw(5);
  TEST_ASSERT_EQUAL(WEB_RECV_FAIL, fill(4));
  TEST_ASSERT_EQUAL(0, GOT);
}

// --------------------------------------------------------------- sink error

void test_sink_error_stops_reading(void) {
  S.failAt = 2;
  fake_recv_data("abcdefghijkl", 0);
  TEST_ASSERT_EQUAL(WEB_RECV_SINK_ERROR, stream(12, 4));
  TEST_ASSERT_EQUAL(8, GOT);  // bytes taken from the socket, incl. the refused piece
  TEST_ASSERT_EQUAL(2, S.calls);
  TEST_ASSERT_EQUAL(2, gFakeRecv.calls);
}

void test_sink_error_on_final_piece(void) {
  S.failAt = 1;
  fake_recv_data("ab", 0);
  TEST_ASSERT_EQUAL(WEB_RECV_SINK_ERROR, stream(2, 4));
  TEST_ASSERT_EQUAL(2, GOT);
}

// --------------------------------------------------------------- arguments

void test_invalid_arguments_fail_without_reading(void) {
  fake_recv_data("abcd", 0);
  TEST_ASSERT_EQUAL(WEB_RECV_FAIL, web_recv_body(NULL, 4, BUF, 4, NULL, NULL, &GOT));
  TEST_ASSERT_EQUAL(WEB_RECV_FAIL, web_recv_body(&R, 4, NULL, 4, NULL, NULL, &GOT));
  TEST_ASSERT_EQUAL(WEB_RECV_FAIL, web_recv_body(&R, 4, BUF, 0, NULL, NULL, &GOT));
  TEST_ASSERT_EQUAL(0, GOT);
  web_recv_t empty;
  web_recv_init(&empty, NULL, NULL, fake_recv_clock, NULL, 1000, 3);
  TEST_ASSERT_EQUAL(WEB_RECV_FAIL, web_recv_body(&empty, 4, BUF, 4, NULL, NULL, NULL));
  web_recv_init(&empty, fake_recv_fn, NULL, NULL, NULL, 1000, 3);
  TEST_ASSERT_EQUAL(WEB_RECV_FAIL, web_recv_body(&empty, 4, BUF, 4, NULL, NULL, NULL));
  TEST_ASSERT_EQUAL(0, gFakeRecv.calls);
  web_recv_init(NULL, fake_recv_fn, NULL, fake_recv_clock, NULL, 1000, 3);  // no crash
}

void test_init_records_the_start_time(void) {
  fake_recv_reset(4242);
  fake_recv_begin(&R);
  TEST_ASSERT_EQUAL_UINT32(4242, R.startMs);
  TEST_ASSERT_EQUAL_UINT32(WEB_RECV_BODY_DEADLINE_MS, R.deadlineMs);
  TEST_ASSERT_EQUAL_UINT32(WEB_RECV_MAX_CONSECUTIVE_TIMEOUTS, R.maxTimeouts);
}

// ------------------------------------------------------------------ replies

static void assert_reply(web_recv_result_t res, int code, const char* message) {
  char out[128];
  TEST_ASSERT_EQUAL(code, web_recv_error_reply(res, out, sizeof(out)));
  JsonDocument doc;
  TEST_ASSERT_TRUE(deserializeJson(doc, out) == DeserializationError::Ok);
  TEST_ASSERT_EQUAL_STRING("error", doc["status"].as<const char*>());
  TEST_ASSERT_EQUAL_STRING(message, doc["message"].as<const char*>());
}

void test_error_reply_codes(void) {
  assert_reply(WEB_RECV_TIMEOUT, 408, "Request body not received in time");
  assert_reply(WEB_RECV_DEADLINE, 408, "Request body not received in time");
  assert_reply(WEB_RECV_FAIL, 400, "Request body incomplete");
}

void test_no_reply_for_closed_ok_and_sink_error(void) {
  char out[8] = "keep";
  TEST_ASSERT_EQUAL(0, web_recv_error_reply(WEB_RECV_CLOSED, out, sizeof(out)));
  TEST_ASSERT_EQUAL(0, web_recv_error_reply(WEB_RECV_OK, out, sizeof(out)));
  TEST_ASSERT_EQUAL(0, web_recv_error_reply(WEB_RECV_SINK_ERROR, out, sizeof(out)));
  TEST_ASSERT_EQUAL_STRING("keep", out);
}

void test_error_reply_too_small_buffer_is_empty(void) {
  char out[10];
  TEST_ASSERT_EQUAL(408, web_recv_error_reply(WEB_RECV_TIMEOUT, out, sizeof(out)));
  TEST_ASSERT_EQUAL_STRING("", out);
  TEST_ASSERT_EQUAL(400, web_recv_error_reply(WEB_RECV_FAIL, NULL, 0));
}

void test_result_names(void) {
  const web_recv_result_t all[] = {WEB_RECV_OK, WEB_RECV_CLOSED, WEB_RECV_TIMEOUT,
                                   WEB_RECV_DEADLINE, WEB_RECV_FAIL, WEB_RECV_SINK_ERROR};
  for (size_t i = 0; i < sizeof(all) / sizeof(all[0]); i++) {
    const char* n = web_recv_result_name(all[i]);
    TEST_ASSERT_NOT_NULL(n);
    TEST_ASSERT_NOT_EQUAL(0, strcmp(n, "unknown"));
  }
  TEST_ASSERT_EQUAL_STRING("unknown", web_recv_result_name((web_recv_result_t)99));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_total_zero_is_ok_without_recv_or_sink);
  RUN_TEST(test_full_body_in_one_recv);
  RUN_TEST(test_full_body_in_many_recvs);
  RUN_TEST(test_never_asks_for_more_than_the_rest_of_the_body);
  RUN_TEST(test_sink_gets_full_buffers_and_one_final_piece);
  RUN_TEST(test_sink_final_on_exact_buffer_multiple);
  RUN_TEST(test_null_sink_with_small_buffer_discards_the_body);
  RUN_TEST(test_peer_close_at_start);
  RUN_TEST(test_peer_close_in_the_middle);
  RUN_TEST(test_peer_close_just_before_the_end);
  RUN_TEST(test_closed_is_never_retried);
  RUN_TEST(test_one_timeout_is_retried);
  RUN_TEST(test_two_consecutive_timeouts_are_retried);
  RUN_TEST(test_three_consecutive_timeouts_end_the_body);
  RUN_TEST(test_four_consecutive_timeouts_stop_at_the_third);
  RUN_TEST(test_progress_resets_the_timeout_count);
  RUN_TEST(test_max_timeouts_zero_counts_as_one);
  RUN_TEST(test_slow_drip_hits_the_overall_deadline);
  RUN_TEST(test_deadline_is_checked_before_each_recv_not_after_completion);
  RUN_TEST(test_deadline_one_ms_before_still_reads);
  RUN_TEST(test_deadline_reached_exactly_stops);
  RUN_TEST(test_deadline_is_shared_by_calls_on_one_request);
  RUN_TEST(test_deadline_survives_clock_wrap);
  RUN_TEST(test_timeouts_count_toward_the_deadline);
  RUN_TEST(test_socket_fail_ends_the_body);
  RUN_TEST(test_other_negative_codes_are_fail);
  RUN_TEST(test_more_bytes_than_asked_is_fail);
  RUN_TEST(test_sink_error_stops_reading);
  RUN_TEST(test_sink_error_on_final_piece);
  RUN_TEST(test_invalid_arguments_fail_without_reading);
  RUN_TEST(test_init_records_the_start_time);
  RUN_TEST(test_error_reply_codes);
  RUN_TEST(test_no_reply_for_closed_ok_and_sink_error);
  RUN_TEST(test_error_reply_too_small_buffer_is_empty);
  RUN_TEST(test_result_names);
  return UNITY_END();
}
