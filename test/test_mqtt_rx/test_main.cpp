// Host-side unit tests for the received-message copy (ISS-013, ISS-014).
// Run with:  pio test -e native -f test_mqtt_rx

#include <string.h>
#include <unity.h>

#include "mqtt_rx.h"
#include "subscriber_command.h"

static mqtt_msg_t gMsg;

void setUp(void) { memset(&gMsg, 0xA5, sizeof(gMsg)); }
void tearDown(void) {}

void test_retain_and_qos_in_library_order(void) {
  // PsychicMqttClient passes (topic, payload, retain, qos, dup).
  TEST_ASSERT_EQUAL(MQTT_RX_OK, mqtt_rx_copy("t", "{}", 1, 0, &gMsg));
  TEST_ASSERT_TRUE(gMsg.retain);
  TEST_ASSERT_EQUAL_UINT8(0, gMsg.qos);
  TEST_ASSERT_EQUAL(MQTT_RX_OK, mqtt_rx_copy("t", "{}", 0, 1, &gMsg));
  TEST_ASSERT_FALSE(gMsg.retain);
  TEST_ASSERT_EQUAL_UINT8(1, gMsg.qos);
}

void test_copies_topic_and_payload(void) {
  TEST_ASSERT_EQUAL(MQTT_RX_OK, mqtt_rx_copy("site/cmd", "{\"value\":1}", 0, 1, &gMsg));
  TEST_ASSERT_EQUAL_STRING("site/cmd", gMsg.topic);
  TEST_ASSERT_EQUAL_STRING("{\"value\":1}", gMsg.payload);
  TEST_ASSERT_EQUAL(11, gMsg.len);
}

void test_empty_payload(void) {
  TEST_ASSERT_EQUAL(MQTT_RX_OK, mqtt_rx_copy("t", "", 0, 1, &gMsg));
  TEST_ASSERT_EQUAL(0, gMsg.len);
  TEST_ASSERT_EQUAL_STRING("", gMsg.payload);
}

void test_null_params(void) {
  TEST_ASSERT_EQUAL(MQTT_RX_INVALID_PARAM, mqtt_rx_copy(NULL, "x", 0, 0, &gMsg));
  TEST_ASSERT_EQUAL(MQTT_RX_INVALID_PARAM, mqtt_rx_copy("t", NULL, 0, 0, &gMsg));
  TEST_ASSERT_EQUAL(MQTT_RX_INVALID_PARAM, mqtt_rx_copy("t", "x", 0, 0, NULL));
}

void test_topic_max_length_fits(void) {
  char topic[MQTT_MAX_TOPIC_LENGTH];
  memset(topic, 'a', sizeof(topic) - 1);
  topic[sizeof(topic) - 1] = '\0';
  TEST_ASSERT_EQUAL(MQTT_RX_OK, mqtt_rx_copy(topic, "{}", 0, 1, &gMsg));
  TEST_ASSERT_EQUAL_STRING(topic, gMsg.topic);
}

void test_topic_too_long_dropped(void) {
  char topic[MQTT_MAX_TOPIC_LENGTH + 1];
  memset(topic, 'a', sizeof(topic) - 1);
  topic[sizeof(topic) - 1] = '\0';
  TEST_ASSERT_EQUAL(MQTT_RX_TOPIC_TOO_LONG, mqtt_rx_copy(topic, "{}", 0, 1, &gMsg));
}

void test_payload_max_length_fits(void) {
  char payload[MQTT_MAX_PAYLOAD_LENGTH];
  memset(payload, ' ', sizeof(payload) - 1);
  memcpy(payload, "{\"value\":1}", 11);
  payload[sizeof(payload) - 1] = '\0';
  TEST_ASSERT_EQUAL(MQTT_RX_OK, mqtt_rx_copy("t", payload, 0, 1, &gMsg));
  TEST_ASSERT_EQUAL(MQTT_MAX_PAYLOAD_LENGTH - 1, gMsg.len);
  TEST_ASSERT_EQUAL_STRING(payload, gMsg.payload);
}

void test_payload_oversize_marked_and_terminated(void) {
  char payload[MQTT_MAX_PAYLOAD_LENGTH + 100];
  memset(payload, ' ', sizeof(payload) - 1);
  memcpy(payload, "{\"value\":1}", 11);
  payload[sizeof(payload) - 1] = '\0';
  TEST_ASSERT_EQUAL(MQTT_RX_OK, mqtt_rx_copy("t", payload, 0, 1, &gMsg));
  TEST_ASSERT_EQUAL(MQTT_MAX_PAYLOAD_LENGTH, gMsg.len);
  TEST_ASSERT_EQUAL(MQTT_MAX_PAYLOAD_LENGTH - 1, strlen(gMsg.payload));
}

// End to end: a payload cut by the copy (a valid-looking prefix) must not be
// accepted by the decoder.
void test_oversize_payload_rejected_by_decoder(void) {
  char payload[MQTT_MAX_PAYLOAD_LENGTH + 1];
  memset(payload, ' ', sizeof(payload) - 1);
  memcpy(payload, "{\"value\":1}", 11);
  payload[sizeof(payload) - 1] = '\0';
  TEST_ASSERT_EQUAL(MQTT_RX_OK, mqtt_rx_copy("t", payload, 0, 1, &gMsg));

  tag_config_t tag;
  memset(&tag, 0, sizeof(tag));
  tag.topicType = TAG_TOPIC_TYPE_SUBSCRIBE;
  tag.access = TAG_ACCESS_WRITE_ONLY;
  tag.dataType = TAG_UINT16;
  tag_value_t v;
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_TOO_LONG,
                    subscriber_command_decode(&tag, gMsg.retain, gMsg.payload, gMsg.len, &v, NULL, 0));
}

void test_retained_message_ignored_end_to_end(void) {
  TEST_ASSERT_EQUAL(MQTT_RX_OK, mqtt_rx_copy("t", "{\"value\":1}", 1, 1, &gMsg));
  tag_config_t tag;
  memset(&tag, 0, sizeof(tag));
  tag.topicType = TAG_TOPIC_TYPE_SUBSCRIBE;
  tag.access = TAG_ACCESS_WRITE_ONLY;
  tag.dataType = TAG_UINT16;
  tag_value_t v;
  TEST_ASSERT_EQUAL(SUBSCRIBER_CMD_IGNORED_RETAINED,
                    subscriber_command_decode(&tag, gMsg.retain, gMsg.payload, gMsg.len, &v, NULL, 0));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_retain_and_qos_in_library_order);
  RUN_TEST(test_copies_topic_and_payload);
  RUN_TEST(test_empty_payload);
  RUN_TEST(test_null_params);
  RUN_TEST(test_topic_max_length_fits);
  RUN_TEST(test_topic_too_long_dropped);
  RUN_TEST(test_payload_max_length_fits);
  RUN_TEST(test_payload_oversize_marked_and_terminated);
  RUN_TEST(test_oversize_payload_rejected_by_decoder);
  RUN_TEST(test_retained_message_ignored_end_to_end);
  return UNITY_END();
}
