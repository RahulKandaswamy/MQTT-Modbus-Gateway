// Host-side unit tests for the tag upload request bookkeeping (web_tag_upload).
// Every path must end a begun upload in exactly one commit or discard.
// Run with:  pio test -e native -f test_web_tag_upload

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unity.h>

#include "web_tag_upload.h"

#define CHUNK 8u

// ------------------------------------------------------------ fake config
typedef struct {
  sys_status_t beginRc;
  sys_status_t writeRc;      // returned from the writeFailAt-th write on (sticky)
  int writeFailAt;           // 1-based; 0 = never
  sys_status_t commitRc;
  const char* commitFault;   // recorded into result by commit, if not NULL
  int begins, writes, commits, discards;
  uint32_t lastId;
  size_t bytes;
  char data[256];
} fake_t;

static fake_t F;

static sys_status_t f_begin(uint32_t* id) {
  F.begins++;
  if (F.beginRc != SYS_OK) { *id = 0; return F.beginRc; }
  *id = 0x1234u + (uint32_t)F.begins;
  F.lastId = *id;
  return SYS_OK;
}
static sys_status_t f_write(uint32_t id, const uint8_t* d, size_t len) {
  F.writes++;
  TEST_ASSERT_EQUAL_UINT32(F.lastId, id);
  if (F.writeFailAt && F.writes >= F.writeFailAt) return F.writeRc;
  TEST_ASSERT_TRUE(F.bytes + len < sizeof(F.data));
  memcpy(F.data + F.bytes, d, len);
  F.bytes += len;
  return SYS_OK;
}
static sys_status_t f_commit(uint32_t id, config_status_t* r) {
  F.commits++;
  TEST_ASSERT_EQUAL_UINT32(F.lastId, id);
  TEST_ASSERT_NOT_NULL(r);
  memset(r, 0, sizeof(*r));
  if (F.commitFault) {
    snprintf(r->faults[0], CONFIG_FAULT_MSG_LEN, "%s", F.commitFault);
    r->faultCount = 1;
    r->faultTotal = 1;
  }
  return F.commitRc;
}
static sys_status_t f_discard(uint32_t id) {
  F.discards++;
  TEST_ASSERT_EQUAL_UINT32(F.lastId, id);
  return SYS_OK;
}

static const web_tag_upload_ops_t kOps = {f_begin, f_write, f_commit, f_discard};

static web_tag_upload_t U;
static config_status_t R;
static web_config_op_t OP;

static bool chunk(uint64_t index, const char* s, bool final) {
  return web_tag_upload_chunk(&U, index, (const uint8_t*)s, strlen(s), final, CHUNK);
}
static sys_status_t finish(bool transportOk) {
  OP = (web_config_op_t)99;
  memset(&R, 0xAB, sizeof(R));
  return web_tag_upload_finish(&U, transportOk, &R, &OP);
}
// Exactly one end call for every begin that succeeded.
static void assert_ended_once(void) {
  int ok = (F.beginRc == SYS_OK) ? F.begins : 0;
  TEST_ASSERT_EQUAL(ok, F.commits + F.discards);
  TEST_ASSERT_FALSE(U.begun);
}

void setUp(void) {
  memset(&F, 0, sizeof(F));
  F.beginRc = SYS_OK;
  F.commitRc = SYS_OK;
  memset(&U, 0, sizeof(U));
  web_tag_upload_reset(&U, &kOps);
}
void tearDown(void) {}

// ----------------------------------------------------------- good uploads

void test_single_chunk_final_commits(void) {
  TEST_ASSERT_TRUE(chunk(0, "[]", true));
  TEST_ASSERT_EQUAL(SYS_OK, finish(true));
  TEST_ASSERT_EQUAL(WEB_CONFIG_OP_UPLOAD, OP);
  TEST_ASSERT_EQUAL(1, F.begins);
  TEST_ASSERT_EQUAL(1, F.commits);
  TEST_ASSERT_EQUAL(0, F.discards);
  TEST_ASSERT_EQUAL_STRING_LEN("[]", F.data, 2);
  assert_ended_once();
}

void test_multi_chunk_in_order_commits_all_bytes(void) {
  TEST_ASSERT_TRUE(chunk(0, "[{\"a\":1}", false));
  TEST_ASSERT_TRUE(chunk(8, ",{\"b\":2}", false));
  TEST_ASSERT_TRUE(chunk(16, "]", true));
  TEST_ASSERT_EQUAL(SYS_OK, finish(true));
  TEST_ASSERT_EQUAL(3, F.writes);
  TEST_ASSERT_EQUAL(17, F.bytes);
  TEST_ASSERT_EQUAL_STRING_LEN("[{\"a\":1},{\"b\":2}]", F.data, 17);
  assert_ended_once();
}

void test_multipart_final_chunk_of_zero_bytes(void) {
  // File of exactly one chunk: full chunk, then the boundary reports final
  // with len 0 at the next index.
  TEST_ASSERT_TRUE(chunk(0, "[1,2,3]\n", false));
  TEST_ASSERT_TRUE(web_tag_upload_chunk(&U, 8, (const uint8_t*)"", 0, true, CHUNK));
  TEST_ASSERT_EQUAL(SYS_OK, finish(true));
  TEST_ASSERT_EQUAL(1, F.writes);  // no write for the empty final chunk
  assert_ended_once();
}

void test_commit_rejection_is_reported(void) {
  F.commitRc = SYS_ERR_INVALID_PARAM;
  F.commitFault = "tag[0]: missing tagId, skipped";
  chunk(0, "[{}]", true);
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, finish(true));
  TEST_ASSERT_EQUAL(WEB_CONFIG_OP_UPLOAD, OP);
  TEST_ASSERT_EQUAL_STRING("tag[0]: missing tagId, skipped", R.faults[0]);
  assert_ended_once();
}

void test_commit_codes_pass_through(void) {
  const sys_status_t codes[] = {SYS_ERR_NO_MEMORY, SYS_ERR_FAIL, SYS_ERR_INVALID_STATE};
  for (size_t i = 0; i < sizeof(codes) / sizeof(codes[0]); i++) {
    setUp();
    F.commitRc = codes[i];
    chunk(0, "[]", true);
    TEST_ASSERT_EQUAL(codes[i], finish(true));
    TEST_ASSERT_EQUAL(WEB_CONFIG_OP_UPLOAD, OP);
    assert_ended_once();
  }
}

// ------------------------------------------------------------ no file data

void test_no_chunks_is_no_file(void) {
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, finish(true));
  TEST_ASSERT_EQUAL(0, F.begins);
  TEST_ASSERT_EQUAL(1, R.faultCount);
  TEST_ASSERT_EQUAL_STRING(WEB_TAG_UPLOAD_MSG_NO_FILE, R.faults[0]);
  TEST_ASSERT_EQUAL(WEB_CONFIG_OP_UPLOAD, OP);
}

void test_no_chunks_and_transport_failure_is_incomplete(void) {
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, finish(false));
  TEST_ASSERT_EQUAL(0, F.begins);
  TEST_ASSERT_EQUAL_STRING(WEB_TAG_UPLOAD_MSG_INCOMPLETE, R.faults[0]);
}

// ------------------------------------------------------------- begin fails

void test_begin_busy_stops_and_reports_409_status(void) {
  F.beginRc = SYS_ERR_BUSY;
  TEST_ASSERT_FALSE(chunk(0, "[", false));
  TEST_ASSERT_FALSE(chunk(1, "]", true));  // ignored
  TEST_ASSERT_EQUAL(SYS_ERR_BUSY, finish(true));
  TEST_ASSERT_EQUAL(WEB_CONFIG_OP_UPLOAD_BEGIN, OP);
  TEST_ASSERT_EQUAL(1, F.begins);
  TEST_ASSERT_EQUAL(0, F.writes + F.commits + F.discards);
  TEST_ASSERT_EQUAL(0, R.faultCount);
}

void test_begin_fail_gets_a_reason(void) {
  F.beginRc = SYS_ERR_FAIL;
  chunk(0, "[]", true);
  TEST_ASSERT_EQUAL(SYS_ERR_FAIL, finish(true));
  TEST_ASSERT_EQUAL(WEB_CONFIG_OP_UPLOAD_BEGIN, OP);
  TEST_ASSERT_EQUAL_STRING(WEB_TAG_UPLOAD_MSG_BEGIN_FAILED, R.faults[0]);
  TEST_ASSERT_EQUAL(0, F.commits + F.discards);
}

void test_begin_not_initialised(void) {
  F.beginRc = SYS_ERR_INVALID_STATE;
  chunk(0, "[]", true);
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_STATE, finish(true));
  TEST_ASSERT_EQUAL(WEB_CONFIG_OP_UPLOAD_BEGIN, OP);
}

void test_begin_invalid_param_is_reported_as_fail(void) {
  F.beginRc = SYS_ERR_INVALID_PARAM;
  chunk(0, "[]", true);
  TEST_ASSERT_EQUAL(SYS_ERR_FAIL, finish(true));
  TEST_ASSERT_EQUAL_STRING(WEB_TAG_UPLOAD_MSG_BEGIN_FAILED, R.faults[0]);
}

// ------------------------------------------------------------- write fails

void test_write_error_stops_and_commit_reports_it(void) {
  F.writeFailAt = 2;
  F.writeRc = SYS_ERR_INVALID_PARAM;
  F.commitRc = SYS_ERR_INVALID_PARAM;
  F.commitFault = "tag_config.json: larger than 262144 bytes";
  TEST_ASSERT_TRUE(chunk(0, "[1,2,3,4", false));
  TEST_ASSERT_FALSE(chunk(8, ",5,6,7,8", false));
  TEST_ASSERT_FALSE(chunk(16, "]", true));  // ignored, no write
  TEST_ASSERT_EQUAL(2, F.writes);
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, finish(true));
  TEST_ASSERT_EQUAL(1, F.commits);
  TEST_ASSERT_EQUAL(0, F.discards);
  TEST_ASSERT_EQUAL_STRING("tag_config.json: larger than 262144 bytes", R.faults[0]);
  assert_ended_once();
}

void test_write_error_then_transport_failure_still_commits_once(void) {
  F.writeFailAt = 1;
  F.writeRc = SYS_ERR_FAIL;
  F.commitRc = SYS_ERR_FAIL;
  chunk(0, "[", false);
  TEST_ASSERT_EQUAL(SYS_ERR_FAIL, finish(false));
  TEST_ASSERT_EQUAL(1, F.commits);
  assert_ended_once();
}

void test_write_expired_upload_reports_409_status(void) {
  F.writeFailAt = 1;
  F.writeRc = SYS_ERR_INVALID_STATE;
  F.commitRc = SYS_ERR_INVALID_STATE;
  chunk(0, "[", false);
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_STATE, finish(true));
  TEST_ASSERT_EQUAL(WEB_CONFIG_OP_UPLOAD, OP);
  assert_ended_once();
}

// ------------------------------------------------- incomplete / malformed

void test_missing_final_chunk_discards(void) {
  chunk(0, "[1,2,3,4", false);  // multipart parse error: no more callbacks
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, finish(true));
  TEST_ASSERT_EQUAL(0, F.commits);
  TEST_ASSERT_EQUAL(1, F.discards);
  TEST_ASSERT_EQUAL_STRING(WEB_TAG_UPLOAD_MSG_INCOMPLETE, R.faults[0]);
  TEST_ASSERT_EQUAL(WEB_CONFIG_OP_UPLOAD, OP);
  assert_ended_once();
}

void test_transport_failure_discards_even_if_final_seen(void) {
  chunk(0, "[]", true);
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, finish(false));
  TEST_ASSERT_EQUAL(0, F.commits);
  TEST_ASSERT_EQUAL(1, F.discards);
  TEST_ASSERT_EQUAL_STRING(WEB_TAG_UPLOAD_MSG_INCOMPLETE, R.faults[0]);
}

void test_zero_length_non_final_chunk_is_connection_lost(void) {
  chunk(0, "[1,2", false);
  TEST_ASSERT_FALSE(web_tag_upload_chunk(&U, 4, (const uint8_t*)"", 0, false, CHUNK));
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, finish(true));
  TEST_ASSERT_EQUAL(1, F.discards);
  TEST_ASSERT_EQUAL_STRING(WEB_TAG_UPLOAD_MSG_INCOMPLETE, R.faults[0]);
  assert_ended_once();
}

void test_zero_length_first_chunk_does_not_begin(void) {
  TEST_ASSERT_FALSE(web_tag_upload_chunk(&U, 0, (const uint8_t*)"", 0, false, CHUNK));
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, finish(true));
  TEST_ASSERT_EQUAL(0, F.begins);
  TEST_ASSERT_EQUAL_STRING(WEB_TAG_UPLOAD_MSG_INCOMPLETE, R.faults[0]);
}

void test_oversized_len_is_connection_lost(void) {
  // A negative recv() result passed through as size_t.
  chunk(0, "[", false);
  TEST_ASSERT_FALSE(web_tag_upload_chunk(&U, 1, (const uint8_t*)"x", (size_t)-2, false, CHUNK));
  TEST_ASSERT_EQUAL(1, F.writes);  // the bad chunk was not written
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, finish(true));
  TEST_ASSERT_EQUAL(1, F.discards);
  assert_ended_once();
}

void test_null_data_is_connection_lost(void) {
  chunk(0, "[", false);
  TEST_ASSERT_FALSE(web_tag_upload_chunk(&U, 1, NULL, 3, false, CHUNK));
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, finish(true));
  TEST_ASSERT_EQUAL(1, F.discards);
}

void test_out_of_order_index_discards(void) {
  chunk(0, "[1,2,3,4", false);
  TEST_ASSERT_FALSE(chunk(9, "]", true));  // expected 8
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, finish(true));
  TEST_ASSERT_EQUAL(1, F.writes);
  TEST_ASSERT_EQUAL(1, F.discards);
  TEST_ASSERT_EQUAL_STRING(WEB_TAG_UPLOAD_MSG_INCOMPLETE, R.faults[0]);
}

void test_first_chunk_not_at_zero_does_not_begin(void) {
  TEST_ASSERT_FALSE(chunk(8, "]", true));
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, finish(true));
  TEST_ASSERT_EQUAL(0, F.begins);
}

void test_chunk_after_final_discards(void) {
  chunk(0, "[]", true);
  TEST_ASSERT_FALSE(chunk(2, "x", false));
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, finish(true));
  TEST_ASSERT_EQUAL(1, F.discards);
  TEST_ASSERT_EQUAL(0, F.commits);
}

// ------------------------------------------------------------ several files

void test_second_file_after_complete_first_discards(void) {
  TEST_ASSERT_TRUE(chunk(0, "[]", true));
  TEST_ASSERT_FALSE(chunk(0, "[1]", true));
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, finish(true));
  TEST_ASSERT_EQUAL(1, F.begins);
  TEST_ASSERT_EQUAL(0, F.commits);
  TEST_ASSERT_EQUAL(1, F.discards);
  TEST_ASSERT_EQUAL_STRING(WEB_TAG_UPLOAD_MSG_MULTIPLE, R.faults[0]);
  assert_ended_once();
}

void test_second_file_during_first_discards(void) {
  chunk(0, "[1,2,3,4", false);
  TEST_ASSERT_FALSE(chunk(0, "[5]", true));
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, finish(true));
  TEST_ASSERT_EQUAL(1, F.discards);
  TEST_ASSERT_EQUAL_STRING(WEB_TAG_UPLOAD_MSG_MULTIPLE, R.faults[0]);
}

// ------------------------------------------------------------- lifecycle

void test_reset_discards_a_leftover_upload(void) {
  chunk(0, "[1,2", false);  // finish never called
  web_tag_upload_reset(&U, &kOps);
  TEST_ASSERT_EQUAL(1, F.discards);
  TEST_ASSERT_FALSE(U.begun);
  // The next request works normally.
  chunk(0, "[]", true);
  TEST_ASSERT_EQUAL(SYS_OK, finish(true));
  TEST_ASSERT_EQUAL(2, F.begins);
  TEST_ASSERT_EQUAL(2, F.commits + F.discards);
}

void test_finish_twice_ends_only_once(void) {
  chunk(0, "[]", true);
  TEST_ASSERT_EQUAL(SYS_OK, finish(true));
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, finish(true));  // nothing begun now
  TEST_ASSERT_EQUAL(1, F.commits);
  TEST_ASSERT_EQUAL(0, F.discards);
}

void test_ended_reports_how_the_upload_ended(void) {
  chunk(0, "[]", true);
  finish(true);
  TEST_ASSERT_EQUAL(WEB_TAG_UPLOAD_END_COMMIT, U.ended);

  web_tag_upload_reset(&U, &kOps);
  TEST_ASSERT_EQUAL(WEB_TAG_UPLOAD_END_NONE, U.ended);
  chunk(0, "[1,2,3,4", false);
  finish(true);
  TEST_ASSERT_EQUAL(WEB_TAG_UPLOAD_END_DISCARD, U.ended);

  web_tag_upload_reset(&U, &kOps);
  finish(true);  // no file
  TEST_ASSERT_EQUAL(WEB_TAG_UPLOAD_END_NONE, U.ended);

  setUp();
  F.writeFailAt = 1;
  F.writeRc = SYS_ERR_FAIL;
  F.commitRc = SYS_ERR_FAIL;
  chunk(0, "[", false);
  finish(true);
  TEST_ASSERT_EQUAL(WEB_TAG_UPLOAD_END_COMMIT, U.ended);

  setUp();
  F.beginRc = SYS_ERR_BUSY;
  chunk(0, "[]", true);
  finish(true);
  TEST_ASSERT_EQUAL(WEB_TAG_UPLOAD_END_NONE, U.ended);
}

void test_null_arguments(void) {
  web_tag_upload_reset(NULL, &kOps);
  TEST_ASSERT_FALSE(web_tag_upload_chunk(NULL, 0, (const uint8_t*)"x", 1, true, CHUNK));
  chunk(0, "[]", true);
  web_config_op_t op;
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, web_tag_upload_finish(&U, true, NULL, &op));
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, web_tag_upload_finish(&U, true, &R, NULL));
  TEST_ASSERT_TRUE(U.begun);  // untouched
  TEST_ASSERT_EQUAL(SYS_OK, finish(true));
  assert_ended_once();
}

// ------------------------------------------------- transport classification

static const web_tag_upload_err_t kAllErrs[] = {
    WEB_TAG_UPLOAD_ERR_NONE, WEB_TAG_UPLOAD_ERR_BEGIN, WEB_TAG_UPLOAD_ERR_WRITE,
    WEB_TAG_UPLOAD_ERR_MULTIPLE, WEB_TAG_UPLOAD_ERR_STREAM};
#define N_ERRS (sizeof(kAllErrs) / sizeof(kAllErrs[0]))

void test_transport_ok_when_loop_succeeded(void) {
  for (size_t i = 0; i < N_ERRS; i++) {
    TEST_ASSERT_TRUE(web_tag_upload_transport_ok(false, WEB_TAG_UPLOAD_RX_OK, kAllErrs[i]));
    TEST_ASSERT_TRUE(web_tag_upload_transport_ok(true, WEB_TAG_UPLOAD_RX_OK, kAllErrs[i]));
  }
}

void test_transport_ok_when_multipart_has_no_boundary(void) {
  for (size_t i = 0; i < N_ERRS; i++) {
    TEST_ASSERT_TRUE(web_tag_upload_transport_ok(true, WEB_TAG_UPLOAD_RX_NO_BOUNDARY, kAllErrs[i]));
    TEST_ASSERT_TRUE(web_tag_upload_transport_ok(false, WEB_TAG_UPLOAD_RX_NO_BOUNDARY, kAllErrs[i]));
  }
}

void test_raw_fail_after_our_refusal_is_not_a_transport_error(void) {
  // Raw body: our callback returned ESP_FAIL to stop reading.
  TEST_ASSERT_TRUE(web_tag_upload_transport_ok(false, WEB_TAG_UPLOAD_RX_FAIL, WEB_TAG_UPLOAD_ERR_BEGIN));
  TEST_ASSERT_TRUE(web_tag_upload_transport_ok(false, WEB_TAG_UPLOAD_RX_FAIL, WEB_TAG_UPLOAD_ERR_WRITE));
  TEST_ASSERT_TRUE(web_tag_upload_transport_ok(false, WEB_TAG_UPLOAD_RX_FAIL, WEB_TAG_UPLOAD_ERR_MULTIPLE));
}

void test_raw_fail_on_broken_stream_or_socket_is_a_transport_error(void) {
  // STREAM: recv() returned 0 / a bad length (peer closed); NONE: socket error.
  TEST_ASSERT_FALSE(web_tag_upload_transport_ok(false, WEB_TAG_UPLOAD_RX_FAIL, WEB_TAG_UPLOAD_ERR_STREAM));
  TEST_ASSERT_FALSE(web_tag_upload_transport_ok(false, WEB_TAG_UPLOAD_RX_FAIL, WEB_TAG_UPLOAD_ERR_NONE));
}

void test_multipart_fail_is_always_a_transport_error(void) {
  // Multipart ignores the callback's return value: a failure is the socket.
  for (size_t i = 0; i < N_ERRS; i++) {
    TEST_ASSERT_FALSE(web_tag_upload_transport_ok(true, WEB_TAG_UPLOAD_RX_FAIL, kAllErrs[i]));
  }
}

void test_raw_peer_close_ends_in_discard(void) {
  // The raw-body path end to end: data, then recv() returns 0 (peer closed).
  TEST_ASSERT_TRUE(chunk(0, "[1,2", false));
  TEST_ASSERT_FALSE(web_tag_upload_chunk(&U, 4, (const uint8_t*)"", 0, false, CHUNK));
  bool ok = web_tag_upload_transport_ok(false, WEB_TAG_UPLOAD_RX_FAIL, U.err);
  TEST_ASSERT_FALSE(ok);
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, finish(ok));
  TEST_ASSERT_EQUAL(0, F.commits);
  TEST_ASSERT_EQUAL(1, F.discards);
  TEST_ASSERT_EQUAL(WEB_TAG_UPLOAD_END_DISCARD, U.ended);
}

void test_missing_ops_never_begins(void) {
  web_tag_upload_reset(&U, NULL);
  TEST_ASSERT_FALSE(chunk(0, "[]", true));
  TEST_ASSERT_EQUAL(SYS_ERR_FAIL, finish(true));
  TEST_ASSERT_EQUAL(WEB_CONFIG_OP_UPLOAD_BEGIN, OP);
  TEST_ASSERT_EQUAL(0, F.begins);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_single_chunk_final_commits);
  RUN_TEST(test_multi_chunk_in_order_commits_all_bytes);
  RUN_TEST(test_multipart_final_chunk_of_zero_bytes);
  RUN_TEST(test_commit_rejection_is_reported);
  RUN_TEST(test_commit_codes_pass_through);
  RUN_TEST(test_no_chunks_is_no_file);
  RUN_TEST(test_no_chunks_and_transport_failure_is_incomplete);
  RUN_TEST(test_begin_busy_stops_and_reports_409_status);
  RUN_TEST(test_begin_fail_gets_a_reason);
  RUN_TEST(test_begin_not_initialised);
  RUN_TEST(test_begin_invalid_param_is_reported_as_fail);
  RUN_TEST(test_write_error_stops_and_commit_reports_it);
  RUN_TEST(test_write_error_then_transport_failure_still_commits_once);
  RUN_TEST(test_write_expired_upload_reports_409_status);
  RUN_TEST(test_missing_final_chunk_discards);
  RUN_TEST(test_transport_failure_discards_even_if_final_seen);
  RUN_TEST(test_zero_length_non_final_chunk_is_connection_lost);
  RUN_TEST(test_zero_length_first_chunk_does_not_begin);
  RUN_TEST(test_oversized_len_is_connection_lost);
  RUN_TEST(test_null_data_is_connection_lost);
  RUN_TEST(test_out_of_order_index_discards);
  RUN_TEST(test_first_chunk_not_at_zero_does_not_begin);
  RUN_TEST(test_chunk_after_final_discards);
  RUN_TEST(test_second_file_after_complete_first_discards);
  RUN_TEST(test_second_file_during_first_discards);
  RUN_TEST(test_reset_discards_a_leftover_upload);
  RUN_TEST(test_finish_twice_ends_only_once);
  RUN_TEST(test_ended_reports_how_the_upload_ended);
  RUN_TEST(test_null_arguments);
  RUN_TEST(test_transport_ok_when_loop_succeeded);
  RUN_TEST(test_transport_ok_when_multipart_has_no_boundary);
  RUN_TEST(test_raw_fail_after_our_refusal_is_not_a_transport_error);
  RUN_TEST(test_raw_fail_on_broken_stream_or_socket_is_a_transport_error);
  RUN_TEST(test_multipart_fail_is_always_a_transport_error);
  RUN_TEST(test_raw_peer_close_ends_in_discard);
  RUN_TEST(test_missing_ops_never_begins);
  return UNITY_END();
}
