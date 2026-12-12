#ifndef MQTT_SERVICE_H
#define MQTT_SERVICE_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "system_err.h"

#define MQTT_MAX_TOPIC_LENGTH  128
#define MQTT_MAX_PAYLOAD_LENGTH 512

/* mqtt_publish() blocks at most this long when the TX queue is full. */
#define MQTT_PUBLISH_QUEUE_TIMEOUT_MS 500u

/* esp-mqtt timeouts, set explicitly in mqtt_init() (both were the esp-mqtt
 * defaults before). Network: bound of one socket operation (TCP connect, TLS
 * handshake, one write, CONNACK read). Reconnect: pause between connect
 * attempts; the esp-mqtt task waits up to half of it per loop turn while
 * disconnected, which is how long esp_mqtt_client_stop() can take there.
 * Stop timeouts of mqtt_service and subscriber are derived from these. */
#define MQTT_NETWORK_TIMEOUT_MS 10000u
#define MQTT_RECONNECT_TIMEOUT_MS 10000u

typedef enum{
    MQTT_STATE_DEINITIALIZED = 610,
    MQTT_STATE_INITIALIZED = 611,
    MQTT_STATE_RUNNING = 612,
    MQTT_STATE_STOPPED = 613
} mqtt_state_t;

typedef enum{
    MQTT_CONN_DISCONNECTED = 620,
    MQTT_CONN_CONNECTING = 621,
    MQTT_CONN_CONNECTED = 622
} mqtt_connection_state_t;

typedef struct{
    const char* broker;
    uint16_t port;
    const char* username;
    const char* password;
    const char* clientId;
    bool secure;
    const char* caCert;
    /* Ignored for the connection, which always uses a clean session (ISS-013,
     * ADR 0019: no commands queued by the broker while offline). false only
     * logs a WARN in mqtt_init(). */
    bool cleanSession;
    bool autoReconnect;
    uint16_t keepAlive;
} mqtt_config_t;

typedef struct{
    char topic[MQTT_MAX_TOPIC_LENGTH];
    char payload[MQTT_MAX_PAYLOAD_LENGTH];
    uint8_t qos;
    bool retain;
    /* Publish: payload length. Received (subscriber): received length capped
     * at MQTT_MAX_PAYLOAD_LENGTH; that value means the payload did not fit and
     * `payload` holds only its start (rejected, never parsed). */
    size_t len;
} mqtt_msg_t;

sys_status_t mqtt_init(const mqtt_config_t* cfg);
sys_status_t mqtt_start(void);
sys_status_t mqtt_stop(void);
sys_status_t mqtt_publish(const mqtt_msg_t *msg);
sys_status_t mqtt_subscribe(const char *topic, uint8_t qos);

// QueueHandle_t mqtt_get_tx_queue(void);
mqtt_state_t mqtt_get_state(void);
mqtt_connection_state_t mqtt_get_connection_state(void);

/**
 * Broker link as announced to the system (ISS-040), one consistent snapshot.
 *
 * connected: APP_EVENT_MQTT_CONNECTED was announced by the current mqtt task
 *   (onConnect accepted, i.e. not during a stop) and not yet matched by
 *   APP_EVENT_MQTT_DISCONNECTED (broker disconnect, or the task cleanup after
 *   a stop). Not the same as mqtt_get_connection_state(), which also shows
 *   CONNECTING and changes before the announcement.
 * connectCount: +1 per announced connection (false -> true), never reset
 *   during a boot; wraps after 2^32 connections, so compare with !=. A changed
 *   count means a new broker session (e.g. resubscribe), even if a
 *   DISCONNECTED/CONNECTED pair was missed in between.
 *
 * Both are updated BEFORE the matching APP_EVENT_MQTT_CONNECTED /
 * _DISCONNECTED is posted. The events only wake readers: a reader that polls
 * this getter corrects an event lost on a full event loop queue.
 *
 * Safe from any task (short critical section, never blocks); valid before
 * mqtt_init() (false / 0). Either pointer may be NULL to skip that value.
 */
void mqtt_get_link(bool *connected, uint32_t *connectCount);

#endif