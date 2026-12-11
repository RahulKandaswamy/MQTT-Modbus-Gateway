// Host-side unit tests for the MQTT link level + connect counter (ISS-040).
// Run with:  pio test -e native -f test_mqtt_link

#include <stddef.h>
#include <stdint.h>
#include <unity.h>

#include "mqtt_link.h"

void setUp(void) {}
void tearDown(void) {}

void test_init_is_disconnected_with_zero_count(void) {
  mqtt_link_t l = MQTT_LINK_INIT;
  TEST_ASSERT_FALSE(l.connected);
  TEST_ASSERT_EQUAL_UINT32(0u, l.connectCount);
}

void test_connected_sets_level_and_increments_count(void) {
  mqtt_link_t l = MQTT_LINK_INIT;
  TEST_ASSERT_TRUE(mqtt_link_on_connected(&l));
  TEST_ASSERT_TRUE(l.connected);
  TEST_ASSERT_EQUAL_UINT32(1u, l.connectCount);
}

void test_connected_duplicate_is_not_announced_and_keeps_count(void) {
  mqtt_link_t l = MQTT_LINK_INIT;
  TEST_ASSERT_TRUE(mqtt_link_on_connected(&l));
  TEST_ASSERT_FALSE(mqtt_link_on_connected(&l));
  TEST_ASSERT_TRUE(l.connected);
  TEST_ASSERT_EQUAL_UINT32(1u, l.connectCount);
}

void test_disconnected_clears_level_and_keeps_count(void) {
  mqtt_link_t l = MQTT_LINK_INIT;
  mqtt_link_on_connected(&l);
  TEST_ASSERT_TRUE(mqtt_link_on_disconnected(&l));
  TEST_ASSERT_FALSE(l.connected);
  TEST_ASSERT_EQUAL_UINT32(1u, l.connectCount);
}

void test_disconnected_without_connect_does_nothing(void) {
  mqtt_link_t l = MQTT_LINK_INIT;
  TEST_ASSERT_FALSE(mqtt_link_on_disconnected(&l));
  TEST_ASSERT_FALSE(l.connected);
  TEST_ASSERT_EQUAL_UINT32(0u, l.connectCount);
}

void test_disconnected_twice_is_announced_once(void) {
  // onDisconnect followed by the task cleanup: only one DISCONNECTED event.
  mqtt_link_t l = MQTT_LINK_INIT;
  mqtt_link_on_connected(&l);
  TEST_ASSERT_TRUE(mqtt_link_on_disconnected(&l));
  TEST_ASSERT_FALSE(mqtt_link_on_disconnected(&l));
  TEST_ASSERT_EQUAL_UINT32(1u, l.connectCount);
}

void test_reconnect_increments_count_per_session(void) {
  mqtt_link_t l = MQTT_LINK_INIT;
  for (uint32_t i = 1; i <= 5; i++) {
    TEST_ASSERT_TRUE(mqtt_link_on_connected(&l));
    TEST_ASSERT_EQUAL_UINT32(i, l.connectCount);
    TEST_ASSERT_TRUE(mqtt_link_on_disconnected(&l));
    TEST_ASSERT_EQUAL_UINT32(i, l.connectCount);
  }
}

void test_lost_event_pair_still_visible_in_count(void) {
  // A reader that saw (connected, 1) and missed a DISCONNECTED/CONNECTED pair
  // still sees connected with a new count: a new session.
  mqtt_link_t l = MQTT_LINK_INIT;
  mqtt_link_on_connected(&l);
  uint32_t seen = l.connectCount;
  mqtt_link_on_disconnected(&l);
  mqtt_link_on_connected(&l);
  TEST_ASSERT_TRUE(l.connected);
  TEST_ASSERT_TRUE(l.connectCount != seen);
}

void test_count_wraps_without_reset(void) {
  mqtt_link_t l = { false, UINT32_MAX };
  TEST_ASSERT_TRUE(mqtt_link_on_connected(&l));
  TEST_ASSERT_EQUAL_UINT32(0u, l.connectCount);
  TEST_ASSERT_TRUE(l.connected);
}

void test_null_link_is_ignored(void) {
  TEST_ASSERT_FALSE(mqtt_link_on_connected(NULL));
  TEST_ASSERT_FALSE(mqtt_link_on_disconnected(NULL));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_init_is_disconnected_with_zero_count);
  RUN_TEST(test_connected_sets_level_and_increments_count);
  RUN_TEST(test_connected_duplicate_is_not_announced_and_keeps_count);
  RUN_TEST(test_disconnected_clears_level_and_keeps_count);
  RUN_TEST(test_disconnected_without_connect_does_nothing);
  RUN_TEST(test_disconnected_twice_is_announced_once);
  RUN_TEST(test_reconnect_increments_count_per_session);
  RUN_TEST(test_lost_event_pair_still_visible_in_count);
  RUN_TEST(test_count_wraps_without_reset);
  RUN_TEST(test_null_link_is_ignored);
  return UNITY_END();
}
