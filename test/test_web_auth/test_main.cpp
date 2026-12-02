// Host-side unit tests for the portal login choice (ISS-030): the web server
// never sets up basic auth with an empty username or password.
// Run with:  pio test -e native -f test_web_auth

#include <string.h>
#include <unity.h>

#include "web_auth.h"

static const char* gUser;
static const char* gPass;

void setUp(void) {
  gUser = NULL;
  gPass = NULL;
}
void tearDown(void) {}

static void assert_recovery(bool substituted) {
  TEST_ASSERT_TRUE(substituted);
  TEST_ASSERT_EQUAL_STRING("admin", gUser);
  TEST_ASSERT_EQUAL_STRING("admin", gPass);
  TEST_ASSERT_EQUAL_STRING(WEB_AUTH_RECOVERY_USERNAME, gUser);
  TEST_ASSERT_EQUAL_STRING(WEB_AUTH_RECOVERY_PASSWORD, gPass);
}

void test_select_empty_password_uses_recovery_pair(void) {
  assert_recovery(web_auth_select("operator", "", &gUser, &gPass));
}

void test_select_empty_username_uses_recovery_pair(void) {
  assert_recovery(web_auth_select("", "secret", &gUser, &gPass));
}

void test_select_both_empty_uses_recovery_pair(void) {
  assert_recovery(web_auth_select("", "", &gUser, &gPass));
}

void test_select_null_username_uses_recovery_pair(void) {
  assert_recovery(web_auth_select(NULL, "secret", &gUser, &gPass));
}

void test_select_null_password_uses_recovery_pair(void) {
  assert_recovery(web_auth_select("operator", NULL, &gUser, &gPass));
}

void test_select_valid_credentials_unchanged(void) {
  const char* user = "operator";
  const char* pass = "s3cret!";
  TEST_ASSERT_FALSE(web_auth_select(user, pass, &gUser, &gPass));
  TEST_ASSERT_EQUAL_PTR(user, gUser);
  TEST_ASSERT_EQUAL_PTR(pass, gPass);
}

void test_select_whitespace_credentials_kept(void) {
  const char* user = " ";
  const char* pass = "\t ";
  TEST_ASSERT_FALSE(web_auth_select(user, pass, &gUser, &gPass));
  TEST_ASSERT_EQUAL_PTR(user, gUser);
  TEST_ASSERT_EQUAL_PTR(pass, gPass);
}

void test_select_single_char_credentials_kept(void) {
  TEST_ASSERT_FALSE(web_auth_select("a", "b", &gUser, &gPass));
  TEST_ASSERT_EQUAL_STRING("a", gUser);
  TEST_ASSERT_EQUAL_STRING("b", gPass);
}

void test_select_admin_admin_is_not_a_substitution(void) {
  TEST_ASSERT_FALSE(web_auth_select("admin", "admin", &gUser, &gPass));
}

void test_select_null_outputs_still_report(void) {
  TEST_ASSERT_TRUE(web_auth_select("", "x", NULL, NULL));
  TEST_ASSERT_FALSE(web_auth_select("u", "x", NULL, NULL));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_select_empty_password_uses_recovery_pair);
  RUN_TEST(test_select_empty_username_uses_recovery_pair);
  RUN_TEST(test_select_both_empty_uses_recovery_pair);
  RUN_TEST(test_select_null_username_uses_recovery_pair);
  RUN_TEST(test_select_null_password_uses_recovery_pair);
  RUN_TEST(test_select_valid_credentials_unchanged);
  RUN_TEST(test_select_whitespace_credentials_kept);
  RUN_TEST(test_select_single_char_credentials_kept);
  RUN_TEST(test_select_admin_admin_is_not_a_substitution);
  RUN_TEST(test_select_null_outputs_still_report);
  return UNITY_END();
}
