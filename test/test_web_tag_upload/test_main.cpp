// Host-side unit tests for the tag upload request bookkeeping (web_tag_upload).
// Every path must end a begun upload in exactly one commit or discard.
// Run with:  pio test -e native -f test_web_tag_upload

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unity.h>

#include <ArduinoJson.h>

#include "../fakes/fake_recv.h"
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

void test_final_chunk_of_zero_bytes_commits(void) {
  // A final chunk of len 0 after a full chunk is accepted (web_recv never
  // sends one, but the bookkeeping does not depend on that).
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
  chunk(0, "[1,2,3,4", false);  // no more chunks, no final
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
  // Defensive: a negative count passed through as size_t.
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

// ------------------------------------- receiving the body (ISS-034, web_recv)
//
// End to end as TagUploadHandler does it: reset -> web_tag_upload_receive on
// a scripted socket -> finish(result == OK).

#define SOCK_MS (WEB_RECV_SOCKET_TIMEOUT_S * 1000u)

static web_recv_t RX;
static uint8_t RXBUF[CHUNK];
static size_t RXGOT;

static void script_begin(void) {
  fake_recv_reset(0);
  fake_recv_begin(&RX);
}
static web_recv_result_t run(size_t total) {
  return web_tag_upload_receive(&U, &RX, total, RXBUF, sizeof(RXBUF), &RXGOT);
}

void test_receive_body_in_chunks_commits(void) {
  script_begin();
  fake_recv_data("[{\"a\":1},", 0);
  fake_recv_data("{\"b\":2}]", 0);
  web_recv_result_t res = run(17);
  TEST_ASSERT_EQUAL(WEB_RECV_OK, res);
  TEST_ASSERT_EQUAL(17, RXGOT);
  TEST_ASSERT_EQUAL(SYS_OK, finish(res == WEB_RECV_OK));
  TEST_ASSERT_EQUAL(1, F.commits);
  TEST_ASSERT_EQUAL(3, F.writes);  // 8 + 8 + 1 bytes
  TEST_ASSERT_EQUAL_STRING_LEN("[{\"a\":1},{\"b\":2}]", F.data, 17);
  assert_ended_once();
}

void test_receive_empty_body_is_no_file(void) {
  script_begin();
  web_recv_result_t res = run(0);
  TEST_ASSERT_EQUAL(WEB_RECV_OK, res);
  TEST_ASSERT_EQUAL(0, gFakeRecv.calls);
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, finish(true));
  TEST_ASSERT_EQUAL(0, F.begins);
  TEST_ASSERT_EQUAL_STRING(WEB_TAG_UPLOAD_MSG_NO_FILE, R.faults[0]);
}

void test_receive_peer_close_at_start_begins_nothing(void) {
  script_begin();
  fake_recv_closed();
  web_recv_result_t res = run(10);
  TEST_ASSERT_EQUAL(WEB_RECV_CLOSED, res);
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, finish(res == WEB_RECV_OK));
  TEST_ASSERT_EQUAL(0, F.begins);
  TEST_ASSERT_EQUAL_STRING(WEB_TAG_UPLOAD_MSG_INCOMPLETE, R.faults[0]);
}

void test_receive_peer_close_mid_body_discards_and_releases(void) {
  script_begin();
  fake_recv_data("[1,2,3,4,5,6", 0);  // one full chunk written, 4 bytes pending
  fake_recv_closed();
  web_recv_result_t res = run(20);
  TEST_ASSERT_EQUAL(WEB_RECV_CLOSED, res);
  TEST_ASSERT_EQUAL(12, RXGOT);
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, finish(res == WEB_RECV_OK));
  TEST_ASSERT_EQUAL(0, F.commits);
  TEST_ASSERT_EQUAL(1, F.discards);
  TEST_ASSERT_EQUAL(WEB_TAG_UPLOAD_END_DISCARD, U.ended);
  assert_ended_once();
}

void test_receive_peer_close_before_the_last_byte_discards(void) {
  script_begin();
  fake_recv_data("[1,2,3]", 0);
  fake_recv_closed();
  web_recv_result_t res = run(8);
  TEST_ASSERT_EQUAL(WEB_RECV_CLOSED, res);
  finish(res == WEB_RECV_OK);
  TEST_ASSERT_EQUAL(0, F.commits);
  assert_ended_once();
}

void test_receive_stalled_client_times_out_and_discards(void) {
  script_begin();
  fake_recv_data("[1,2,3,4,", 0);
  for (int i = 0; i < 5; i++) fake_recv_timeout(SOCK_MS);
  web_recv_result_t res = run(20);
  TEST_ASSERT_EQUAL(WEB_RECV_TIMEOUT, res);
  TEST_ASSERT_EQUAL(1 + 1 + WEB_RECV_MAX_CONSECUTIVE_TIMEOUTS, gFakeRecv.calls);
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, finish(res == WEB_RECV_OK));
  TEST_ASSERT_EQUAL(1, F.discards);
  assert_ended_once();
}

void test_receive_slow_drip_hits_the_deadline_and_discards(void) {
  script_begin();
  static const char kBytes[] = "[1,2,3,4,5,6,7,8,9,0,1,2,3,4,5,6,7,8,9]";
  for (int i = 0; i < 39; i++) fake_recv_push(FR_DATA, kBytes + i, 1, 4000, 0);
  web_recv_result_t res = run(39);
  TEST_ASSERT_EQUAL(WEB_RECV_DEADLINE, res);
  TEST_ASSERT_EQUAL(15, RXGOT);  // byte k is asked for at (k-1) x 4 s
  finish(res == WEB_RECV_OK);
  TEST_ASSERT_EQUAL(0, F.commits);
  TEST_ASSERT_EQUAL(1, F.discards);
}

void test_receive_socket_fail_discards(void) {
  script_begin();
  fake_recv_data("[1,2,3,4,", 0);
  fake_recv_fail();
  web_recv_result_t res = run(20);
  TEST_ASSERT_EQUAL(WEB_RECV_FAIL, res);
  finish(res == WEB_RECV_OK);
  TEST_ASSERT_EQUAL(1, F.discards);
  assert_ended_once();
}

void test_receive_begin_busy_drains_the_rest(void) {
  // Another upload holds the lock: the body is still read to the end so the
  // 409 reply reaches the client.
  F.beginRc = SYS_ERR_BUSY;
  script_begin();
  fake_recv_data("[1,2,3,4,5,6,7,8,9]", 0);
  web_recv_result_t res = run(19);
  TEST_ASSERT_EQUAL(WEB_RECV_OK, res);
  TEST_ASSERT_EQUAL(19, RXGOT);
  TEST_ASSERT_EQUAL(0, gFakeRecv.overCalls);
  TEST_ASSERT_EQUAL(gFakeRecv.count, gFakeRecv.pos);  // everything consumed
  TEST_ASSERT_EQUAL(SYS_ERR_BUSY, finish(true));
  TEST_ASSERT_EQUAL(WEB_CONFIG_OP_UPLOAD_BEGIN, OP);
  TEST_ASSERT_EQUAL(1, F.begins);
  TEST_ASSERT_EQUAL(0, F.writes);
}

void test_receive_write_error_drains_then_commit_reports(void) {
  F.writeFailAt = 1;
  F.writeRc = SYS_ERR_INVALID_PARAM;
  F.commitRc = SYS_ERR_INVALID_PARAM;
  script_begin();
  fake_recv_data("[1,2,3,4,5,6,7,8,9]", 0);
  web_recv_result_t res = run(19);
  TEST_ASSERT_EQUAL(WEB_RECV_OK, res);
  TEST_ASSERT_EQUAL(1, F.writes);  // nothing written after the error
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, finish(true));
  TEST_ASSERT_EQUAL(1, F.commits);
  assert_ended_once();
}

void test_receive_close_while_draining_is_closed(void) {
  F.beginRc = SYS_ERR_BUSY;
  script_begin();
  fake_recv_data("[1,2,3,4,5", 0);
  fake_recv_closed();
  web_recv_result_t res = run(19);
  TEST_ASSERT_EQUAL(WEB_RECV_CLOSED, res);
  TEST_ASSERT_EQUAL(10, RXGOT);
  TEST_ASSERT_EQUAL(SYS_ERR_BUSY, finish(false));  // nothing begun: begin's status
}

void test_receive_drain_shares_the_deadline(void) {
  F.beginRc = SYS_ERR_BUSY;
  script_begin();
  fake_recv_push(FR_DATA, "[1,2,3,4", 8, 50000, 0);  // refused at 50 s
  fake_recv_push(FR_DATA, ",5,6,7,8", 8, 15000, 0);  // drained, now 65 s
  fake_recv_data("]", 0);
  TEST_ASSERT_EQUAL(WEB_RECV_DEADLINE, run(17));
  TEST_ASSERT_EQUAL(16, RXGOT);
}

void test_receive_invalid_arguments(void) {
  script_begin();
  TEST_ASSERT_EQUAL(WEB_RECV_FAIL, web_tag_upload_receive(NULL, &RX, 4, RXBUF, sizeof(RXBUF), &RXGOT));
  TEST_ASSERT_EQUAL(WEB_RECV_FAIL, web_tag_upload_receive(&U, &RX, 4, NULL, sizeof(RXBUF), &RXGOT));
  TEST_ASSERT_EQUAL(WEB_RECV_FAIL, web_tag_upload_receive(&U, &RX, 4, RXBUF, 0, NULL));
  TEST_ASSERT_EQUAL(0, RXGOT);
  TEST_ASSERT_EQUAL(WEB_RECV_FAIL, web_tag_upload_receive(&U, NULL, 4, RXBUF, sizeof(RXBUF), NULL));
  TEST_ASSERT_EQUAL(0, F.begins);
}

// --------------------------------------------- multipart refused (415, B1)

void test_multipart_content_types_are_detected(void) {
  TEST_ASSERT_TRUE(web_tag_upload_is_multipart("multipart/form-data; boundary=----x"));
  TEST_ASSERT_TRUE(web_tag_upload_is_multipart("multipart/form-data"));
  TEST_ASSERT_TRUE(web_tag_upload_is_multipart("Multipart/Form-Data; boundary=x"));
  TEST_ASSERT_TRUE(web_tag_upload_is_multipart("  multipart/mixed"));
  TEST_ASSERT_TRUE(web_tag_upload_is_multipart("\tMULTIPART/form-data"));
}

void test_raw_content_types_are_not_multipart(void) {
  TEST_ASSERT_FALSE(web_tag_upload_is_multipart(NULL));
  TEST_ASSERT_FALSE(web_tag_upload_is_multipart(""));
  TEST_ASSERT_FALSE(web_tag_upload_is_multipart("application/json"));
  TEST_ASSERT_FALSE(web_tag_upload_is_multipart("application/octet-stream"));
  TEST_ASSERT_FALSE(web_tag_upload_is_multipart("text/plain; note=multipart/form-data"));
  TEST_ASSERT_FALSE(web_tag_upload_is_multipart("multipart"));
  TEST_ASSERT_FALSE(web_tag_upload_is_multipart("multipar"));
}

void test_multipart_reply_is_415_json_with_curl_hint(void) {
  char out[WEB_CONFIG_API_JSON_MAX_LEN + 1];
  TEST_ASSERT_EQUAL(415, web_tag_upload_multipart_reply(out, sizeof(out)));
  JsonDocument doc;
  TEST_ASSERT_TRUE(deserializeJson(doc, out) == DeserializationError::Ok);
  TEST_ASSERT_EQUAL_STRING("error", doc["status"].as<const char*>());
  TEST_ASSERT_EQUAL_STRING(WEB_TAG_UPLOAD_MSG_MULTIPART, doc["message"].as<const char*>());
  TEST_ASSERT_NOT_NULL(strstr(doc["message"].as<const char*>(), "--data-binary @tag_config.json"));
  TEST_ASSERT_NOT_NULL(strstr(doc["message"].as<const char*>(), "\"Content-Type: application/json\""));
}

void test_multipart_reply_too_small_buffer_is_empty(void) {
  size_t need = strlen("{\"status\":\"error\",\"message\":\"\"}") +
                strlen(WEB_TAG_UPLOAD_MSG_MULTIPART) + 2;  // 2 escaped quotes
  char out[512];
  TEST_ASSERT_TRUE(need + 1 <= sizeof(out));
  TEST_ASSERT_EQUAL(415, web_tag_upload_multipart_reply(out, need + 1));
  TEST_ASSERT_EQUAL(need, strlen(out));  // exact fit
  TEST_ASSERT_EQUAL(415, web_tag_upload_multipart_reply(out, need));
  TEST_ASSERT_EQUAL_STRING("", out);
  TEST_ASSERT_EQUAL(415, web_tag_upload_multipart_reply(out, 1));
  TEST_ASSERT_EQUAL_STRING("", out);
  TEST_ASSERT_EQUAL(415, web_tag_upload_multipart_reply(NULL, 10));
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
  RUN_TEST(test_final_chunk_of_zero_bytes_commits);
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
  RUN_TEST(test_receive_body_in_chunks_commits);
  RUN_TEST(test_receive_empty_body_is_no_file);
  RUN_TEST(test_receive_peer_close_at_start_begins_nothing);
  RUN_TEST(test_receive_peer_close_mid_body_discards_and_releases);
  RUN_TEST(test_receive_peer_close_before_the_last_byte_discards);
  RUN_TEST(test_receive_stalled_client_times_out_and_discards);
  RUN_TEST(test_receive_slow_drip_hits_the_deadline_and_discards);
  RUN_TEST(test_receive_socket_fail_discards);
  RUN_TEST(test_receive_begin_busy_drains_the_rest);
  RUN_TEST(test_receive_write_error_drains_then_commit_reports);
  RUN_TEST(test_receive_close_while_draining_is_closed);
  RUN_TEST(test_receive_drain_shares_the_deadline);
  RUN_TEST(test_receive_invalid_arguments);
  RUN_TEST(test_multipart_content_types_are_detected);
  RUN_TEST(test_raw_content_types_are_not_multipart);
  RUN_TEST(test_multipart_reply_is_415_json_with_curl_hint);
  RUN_TEST(test_multipart_reply_too_small_buffer_is_empty);
  RUN_TEST(test_missing_ops_never_begins);
  return UNITY_END();
}
