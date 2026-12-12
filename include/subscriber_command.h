#ifndef SUBSCRIBER_COMMAND_H
#define SUBSCRIBER_COMMAND_H

/**
 * @file subscriber_command.h
 * @brief Decision for one MQTT write command (ISS-013, ADR 0019): may it be
 *        written, and with which value. No Arduino / FreeRTOS: host-tested in
 *        test/test_subscriber_command.
 *
 * Command format: a JSON object with a "value" member, e.g. {"value":42}.
 * Rules, checked in this order (the first that fails decides):
 *   1. the tag is a command tag: topicType SUBSCRIBE, access WRITE_ONLY
 *      (READ_WRITE is ISS-012);
 *   2. retained && !tag->acceptRetained -> IGNORED_RETAINED, before parsing;
 *   3. payload: at most SUBSCRIBER_CMD_MAX_PAYLOAD_LEN bytes, no NUL inside;
 *      tag->dataType one of BOOL..FLOAT32 (else UNSUPPORTED_TYPE);
 *      valid JSON (ArduinoJson leniency: 'single' quoted and unquoted keys
 *      are accepted); only whitespace after the closing '}'; no nested
 *      object/array anywhere, also not in ignored keys (nesting limit 1);
 *      a top-level object; exactly one "value" member (missing or duplicated
 *      is rejected, in any key spelling such as 'value' or "value";
 *      other keys are ignored);
 *   4. the value against tag->dataType (a number is judged by its value, so
 *      5 and 5.0 are the same number; never clamped, never wrapped):
 *      - BOOL: true / false, or the number 0 or 1 (0.0 / 1.0 too). Any other
 *        number -> OUT_OF_RANGE; strings ("true", "1"), null -> WRONG_TYPE.
 *      - UINT16 / INT16 / UINT32 / INT32: a number with an integer value in
 *        the type's range. 5.5 -> NOT_INTEGER; 70000 for UINT16, -1 for
 *        unsigned types -> OUT_OF_RANGE; strings, bools, null -> WRONG_TYPE.
 *      - FLOAT32: any finite number with |v| <= FLT_MAX that does not
 *        underflow to 0 (1e39, 1e-50 -> OUT_OF_RANGE; a JSON overflow such as
 *        1e400 parses as infinity -> OUT_OF_RANGE). NaN / Infinity are not
 *        JSON and fail as INVALID_JSON. Rounding to the nearest float is
 *        normal float behaviour (0.1 is stored as 0.1f). A literal below
 *        the double range (1e-400) is already 0 after parsing and is
 *        accepted as 0. -0.0 is written as +0.0 (bits 0x00000000).
 *      - STRING and other types -> UNSUPPORTED_TYPE.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "tag_types.h"

/* Longest accepted command payload in bytes (without the NUL). Equals
 * MQTT_MAX_PAYLOAD_LENGTH - 1 (subscriber.cpp asserts it): a received
 * mqtt_msg_t whose len is larger did not fit and is rejected, never parsed
 * truncated. */
#define SUBSCRIBER_CMD_MAX_PAYLOAD_LEN 511u

typedef enum {
  SUBSCRIBER_CMD_OK = 650,               /* *out holds the value to write */
  SUBSCRIBER_CMD_INVALID_PARAM = 651,    /* NULL tag / payload / out */
  SUBSCRIBER_CMD_NOT_COMMAND_TAG = 652,  /* topicType is not SUBSCRIBE */
  SUBSCRIBER_CMD_NOT_WRITABLE = 653,     /* access is not WRITE_ONLY */
  SUBSCRIBER_CMD_IGNORED_RETAINED = 654, /* retain flag, acceptRetained false */
  SUBSCRIBER_CMD_TOO_LONG = 655,         /* len > SUBSCRIBER_CMD_MAX_PAYLOAD_LEN */
  SUBSCRIBER_CMD_INVALID_JSON = 656,     /* syntax, empty, NUL inside, trailing data, nesting */
  SUBSCRIBER_CMD_NOT_OBJECT = 657,       /* top level is not a JSON object */
  SUBSCRIBER_CMD_MISSING_VALUE = 658,    /* no "value" member */
  SUBSCRIBER_CMD_DUPLICATE_VALUE = 659,  /* more than one "value" member */
  SUBSCRIBER_CMD_WRONG_TYPE = 660,       /* JSON type does not fit the tag type */
  SUBSCRIBER_CMD_NOT_INTEGER = 661,      /* integer tag, number with a fraction */
  SUBSCRIBER_CMD_OUT_OF_RANGE = 662,     /* number outside the tag type's range */
  SUBSCRIBER_CMD_UNSUPPORTED_TYPE = 663, /* tag dataType cannot be commanded */
  SUBSCRIBER_CMD_NO_MEMORY = 664         /* JSON parser ran out of memory */
} subscriber_cmd_result_t;

/**
 * Decide one command for `tag`.
 *
 * payload/len: the received bytes; payload need not be NUL-terminated.
 * out: written only on SUBSCRIBER_CMD_OK (the union member of tag->dataType).
 * detail/detailLen (optional, detail may be NULL): on WRONG_TYPE, NOT_INTEGER
 *   and OUT_OF_RANGE the rejected value as JSON text (truncated to fit,
 *   always NUL-terminated); empty string for every other result.
 *
 * Memory: the parse keeps only "value" (filter) and allows no nesting, so the
 * transient heap use is bounded by the payload length (<= 511 bytes).
 */
subscriber_cmd_result_t subscriber_command_decode(const tag_config_t* tag, bool retained,
                                                  const char* payload, size_t len,
                                                  tag_value_t* out, char* detail,
                                                  size_t detailLen);

/* Short reason for logs, e.g. "out of range". Never NULL. */
const char* subscriber_cmd_result_str(subscriber_cmd_result_t r);

/* Data type name for logs, e.g. "UINT16". Never NULL. */
const char* subscriber_cmd_type_name(tag_type_t t);

#endif
