#ifndef TAG_TYPES_H
#define TAG_TYPES_H

/**
 * @file tag_types.h
 * @brief Plain data types shared by the tag registry, runtime and codecs.
 *
 * This header must stay free of Arduino / ESP-IDF includes so that code which
 * only depends on it (e.g. modbus_codec) can be unit-tested on the host
 * with `pio test -e native`.
 */

#include <stdbool.h>
#include <stdint.h>

/* Largest valid tagId (0 is valid too). The top bit of the 32-bit eModbus
 * request token is reserved to mark write requests (token = tagId |
 * 0x80000000, ISS-009), so a tagId must fit in 31 bits. config_parse_tags
 * skips tags above this value. */
#define TAG_ID_MAX 0x7FFFFFFFUL

/* Longest tag topic in bytes, without the terminating NUL. The MQTT client
 * copies a received topic into char[MQTT_MAX_TOPIC_LENGTH] and drops longer
 * ones (mqtt_rx_copy), so a longer SUBSCRIBE topic would never receive a
 * command. Must stay equal to MQTT_MAX_TOPIC_LENGTH - 1 (include/mqtt_service.h).
 * config_parse_tags skips tags with a longer topic. */
#define TAG_TOPIC_MAX_LEN 127

typedef enum {
  WORD_ABCD = 10,
  WORD_CDAB = 11,
  WORD_BADC = 12,
  WORD_DCBA = 13
} word_order_t;

typedef enum {
  TAG_ACCESS_READ_ONLY = 20,
  TAG_ACCESS_WRITE_ONLY = 21,
  TAG_ACCESS_READ_WRITE = 22
} tag_access_t;

typedef enum {
  TAG_SOURCE_MODBUS = 30,
  TAG_SOURCE_CAN = 31,
  TAG_SOURCE_SYSTEM = 32,
} tag_source_t;

typedef enum {
  TAG_TOPIC_TYPE_SUBSCRIBE = 40,
  TAG_TOPIC_TYPE_PUBLISH = 41
} tag_topic_type_t;

typedef enum {
  TAG_BOOL = 50,
  TAG_UINT16 = 51,
  TAG_INT16 = 52,
  TAG_UINT32 = 53,
  TAG_INT32 = 54,
  TAG_FLOAT32 = 55,
  TAG_STRING = 56
} tag_type_t;

typedef union {
  bool bv;
  uint16_t u16v;
  int16_t i16v;
  uint32_t u32v;
  int32_t i32v;
  float f32v;
  char strv[64];
} tag_value_t;

typedef struct {
  uint8_t slaveId;
  uint16_t address;
  uint16_t quantity;
  uint8_t functionCode;
  word_order_t wordOrder;
} tag_modbus_config_t;

typedef struct {
  uint8_t pin;
} tag_gpio_config_t;

typedef union {
  tag_modbus_config_t modbus;
  tag_gpio_config_t gpio;
} tag_source_config_t;

/**
 * Tag configuration.
 *
 * String ownership: `name`, `unit` and `topic` are heap copies made with
 * malloc() by config_parse_tags(). While they sit in a config_tag_list_t they
 * belong to that list (released by config_tag_list_free()). tag_registry_add()
 * takes ownership of them; the registry releases them with free() when it is
 * re-initialised. Never point them at string literals or stack memory.
 */
typedef struct {
  uint32_t tagId;
  const char* name;
  const char* unit;
  const char* topic;
  tag_topic_type_t topicType;
  tag_source_t source;
  tag_access_t access;
  tag_type_t dataType;
  tag_source_config_t sourceConfig;
  /* JSON "acceptRetained" (optional, default false). When true, a command for
   * this tag delivered with the MQTT retain flag is accepted; false = retained
   * commands are ignored (ADR 0019). Only meaningful for command tags
   * (topicType SUBSCRIBE with write access); kept but without effect on
   * other tags. */
  bool acceptRetained;
} tag_config_t;

#endif
