// Copy of one received MQTT message (ISS-013, ISS-014). Pure, host-tested.

#include "mqtt_rx.h"

#include <string.h>

#include "tag_types.h"

static_assert(MQTT_MAX_TOPIC_LENGTH == TAG_TOPIC_MAX_LEN + 1,
              "config topic limit must match the MQTT rx buffer");

mqtt_rx_result_t mqtt_rx_copy(const char* topic, const char* payload, int retain, int qos,
                              mqtt_msg_t* out) {
  if (topic == NULL || payload == NULL || out == NULL) return MQTT_RX_INVALID_PARAM;
  memset(out, 0, sizeof(*out));

  size_t topicLen = strnlen(topic, sizeof(out->topic));
  if (topicLen >= sizeof(out->topic)) return MQTT_RX_TOPIC_TOO_LONG;
  memcpy(out->topic, topic, topicLen);
  out->topic[topicLen] = '\0';

  // PsychicMqttClient passes the payload as a NUL-terminated copy WITHOUT its
  // length, so the length can only come from strnlen: bytes after an embedded
  // NUL are invisible here (a binary or "{...}\0..." payload is seen up to its
  // first NUL; the subscriber only accepts a complete JSON object anyway).
  out->len = strnlen(payload, sizeof(out->payload));
  size_t copyLen = out->len < sizeof(out->payload) ? out->len : sizeof(out->payload) - 1;
  memcpy(out->payload, payload, copyLen);
  out->payload[copyLen] = '\0';

  out->qos = (qos >= 0 && qos <= 2) ? (uint8_t)qos : 0;
  out->retain = (retain != 0);
  return MQTT_RX_OK;
}
