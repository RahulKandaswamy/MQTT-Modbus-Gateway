// Host-side tests for the one-shot link-event drop switch behind
// `fault drop-event <name>` (system_fault_drop, ISS-040 hardware test).
// Run with:  pio test -e native -f test_system_fault_drop

#include <unity.h>

#include "system_fault_drop.h"

void setUp(void) { system_fault_drop_disarm_all(); }
void tearDown(void) {}

void test_parse_each_event_name_gives_its_bit(void) {
  uint32_t m = 0;
  TEST_ASSERT_EQUAL(SYS_OK, system_fault_drop_parse("network-up", &m));
  TEST_ASSERT_EQUAL_HEX32(system_fault_drop_bit(SYSTEM_FAULT_DROP_ID_NETWORK_UP), m);
  TEST_ASSERT_EQUAL(SYS_OK, system_fault_drop_parse("network-down", &m));
  TEST_ASSERT_EQUAL_HEX32(system_fault_drop_bit(SYSTEM_FAULT_DROP_ID_NETWORK_DOWN), m);
  TEST_ASSERT_EQUAL(SYS_OK, system_fault_drop_parse("mqtt-connected", &m));
  TEST_ASSERT_EQUAL_HEX32(system_fault_drop_bit(SYSTEM_FAULT_DROP_ID_MQTT_CONNECTED), m);
  TEST_ASSERT_EQUAL(SYS_OK, system_fault_drop_parse("mqtt-disconnected", &m));
  TEST_ASSERT_EQUAL_HEX32(system_fault_drop_bit(SYSTEM_FAULT_DROP_ID_MQTT_DISCONNECTED), m);
}

void test_parse_all_link_and_none(void) {
  uint32_t m = 0;
  TEST_ASSERT_EQUAL(SYS_OK, system_fault_drop_parse("all-link", &m));
  uint32_t all = system_fault_drop_bit(SYSTEM_FAULT_DROP_ID_NETWORK_UP) |
                 system_fault_drop_bit(SYSTEM_FAULT_DROP_ID_NETWORK_DOWN) |
                 system_fault_drop_bit(SYSTEM_FAULT_DROP_ID_MQTT_CONNECTED) |
                 system_fault_drop_bit(SYSTEM_FAULT_DROP_ID_MQTT_DISCONNECTED);
  TEST_ASSERT_EQUAL_HEX32(all, m);
  m = 7;
  TEST_ASSERT_EQUAL(SYS_OK, system_fault_drop_parse("none", &m));
  TEST_ASSERT_EQUAL_HEX32(0, m);
}

void test_parse_rejects_unknown_null_and_case(void) {
  uint32_t m = 0x55;
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, system_fault_drop_parse(NULL, &m));
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, system_fault_drop_parse("", &m));
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, system_fault_drop_parse("MQTT-CONNECTED", &m));
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, system_fault_drop_parse("mqtt-connected2", &m));
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, system_fault_drop_parse("mqtt", &m));
  TEST_ASSERT_EQUAL_HEX32(0x55, m);  // unchanged on error
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, system_fault_drop_parse("none", NULL));
}

void test_bits_are_distinct_and_other_ids_have_none(void) {
  uint32_t seen = 0;
  for (int32_t id = SYSTEM_FAULT_DROP_ID_NETWORK_UP; id <= SYSTEM_FAULT_DROP_ID_MQTT_DISCONNECTED; id++) {
    uint32_t b = system_fault_drop_bit(id);
    TEST_ASSERT_NOT_EQUAL(0, b);
    TEST_ASSERT_EQUAL_HEX32(0, seen & b);
    seen |= b;
    TEST_ASSERT_NOT_NULL(system_fault_drop_name(id));
  }
  TEST_ASSERT_EQUAL_HEX32(0, system_fault_drop_bit(404));  // APP_EVENT_MODBUS_NETWORK_UP
  TEST_ASSERT_EQUAL_HEX32(0, system_fault_drop_bit(399));
  TEST_ASSERT_EQUAL_HEX32(0, system_fault_drop_bit(-1));
  TEST_ASSERT_NULL(system_fault_drop_name(406));
  TEST_ASSERT_EQUAL_STRING("mqtt-connected", system_fault_drop_name(SYSTEM_FAULT_DROP_ID_MQTT_CONNECTED));
}

void test_take_without_arm_drops_nothing(void) {
  for (int32_t id = 398; id <= 408; id++) TEST_ASSERT_FALSE(system_fault_drop_take(id));
}

void test_arm_drops_exactly_one_post_of_that_event(void) {
  system_fault_drop_arm(system_fault_drop_bit(SYSTEM_FAULT_DROP_ID_MQTT_CONNECTED));
  TEST_ASSERT_FALSE(system_fault_drop_take(SYSTEM_FAULT_DROP_ID_NETWORK_UP));  // other event: posted
  TEST_ASSERT_FALSE(system_fault_drop_take(SYSTEM_FAULT_DROP_ID_MQTT_DISCONNECTED));
  TEST_ASSERT_TRUE(system_fault_drop_take(SYSTEM_FAULT_DROP_ID_MQTT_CONNECTED));   // dropped
  TEST_ASSERT_FALSE(system_fault_drop_take(SYSTEM_FAULT_DROP_ID_MQTT_CONNECTED));  // one-shot
  TEST_ASSERT_EQUAL_HEX32(0, system_fault_drop_armed());
}

void test_arm_twice_is_still_one_drop(void) {
  uint32_t b = system_fault_drop_bit(SYSTEM_FAULT_DROP_ID_NETWORK_UP);
  system_fault_drop_arm(b);
  system_fault_drop_arm(b);
  TEST_ASSERT_TRUE(system_fault_drop_take(SYSTEM_FAULT_DROP_ID_NETWORK_UP));
  TEST_ASSERT_FALSE(system_fault_drop_take(SYSTEM_FAULT_DROP_ID_NETWORK_UP));
}

void test_all_link_drops_one_of_each_then_nothing(void) {
  uint32_t m = 0;
  TEST_ASSERT_EQUAL(SYS_OK, system_fault_drop_parse("all-link", &m));
  system_fault_drop_arm(m);
  for (int32_t id = SYSTEM_FAULT_DROP_ID_NETWORK_UP; id <= SYSTEM_FAULT_DROP_ID_MQTT_DISCONNECTED; id++) {
    TEST_ASSERT_TRUE(system_fault_drop_take(id));
    TEST_ASSERT_FALSE(system_fault_drop_take(id));
  }
  TEST_ASSERT_EQUAL_HEX32(0, system_fault_drop_armed());
}

void test_arm_ignores_unknown_bits(void) {
  system_fault_drop_arm(0xFFFFFFFFu);
  uint32_t m = 0;
  TEST_ASSERT_EQUAL(SYS_OK, system_fault_drop_parse("all-link", &m));
  TEST_ASSERT_EQUAL_HEX32(m, system_fault_drop_armed());
}

void test_disarm_all_clears_every_drop(void) {
  uint32_t m = 0;
  TEST_ASSERT_EQUAL(SYS_OK, system_fault_drop_parse("all-link", &m));
  system_fault_drop_arm(m);
  system_fault_drop_disarm_all();
  TEST_ASSERT_EQUAL_HEX32(0, system_fault_drop_armed());
  TEST_ASSERT_FALSE(system_fault_drop_take(SYSTEM_FAULT_DROP_ID_NETWORK_DOWN));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_parse_each_event_name_gives_its_bit);
  RUN_TEST(test_parse_all_link_and_none);
  RUN_TEST(test_parse_rejects_unknown_null_and_case);
  RUN_TEST(test_bits_are_distinct_and_other_ids_have_none);
  RUN_TEST(test_take_without_arm_drops_nothing);
  RUN_TEST(test_arm_drops_exactly_one_post_of_that_event);
  RUN_TEST(test_arm_twice_is_still_one_drop);
  RUN_TEST(test_all_link_drops_one_of_each_then_nothing);
  RUN_TEST(test_arm_ignores_unknown_bits);
  RUN_TEST(test_disarm_all_clears_every_drop);
  return UNITY_END();
}
