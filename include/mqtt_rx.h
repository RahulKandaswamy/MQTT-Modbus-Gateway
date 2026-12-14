#ifndef MQTT_RX_H
#define MQTT_RX_H

/**
 * @file mqtt_rx.h
 * @brief Copy of one received MQTT message into an mqtt_msg_t (ISS-013,
 *        ISS-014). Pure: host-tested in test/test_mqtt_rx.
 */

#include <stdbool.h>

#include "mqtt_service.h"

typedef enum {
  MQTT_RX_OK = 630,           /* *out filled; out->len may still mark an oversize payload */
  MQTT_RX_INVALID_PARAM = 631,
  MQTT_RX_TOPIC_TOO_LONG = 632 /* topic does not fit: dropped (a cut topic could match another tag) */
} mqtt_rx_result_t;

/**
 * Arguments in the PsychicMqttClient onMessage order: retain BEFORE qos.
 * topic/payload: NUL-terminated (as PsychicMqttClient delivers them). The
 * library passes no payload length, so it is taken with strnlen: bytes after
 * an embedded NUL are invisible.
 * out->len: payload length, capped at MQTT_MAX_PAYLOAD_LENGTH; that value means
 * the payload did not fit and out->payload holds only its first
 * MQTT_MAX_PAYLOAD_LENGTH - 1 bytes (the subscriber rejects it).
 */
mqtt_rx_result_t mqtt_rx_copy(const char* topic, const char* payload, int retain, int qos,
                              mqtt_msg_t* out);

#endif
