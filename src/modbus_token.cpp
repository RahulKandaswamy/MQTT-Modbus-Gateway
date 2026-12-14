#include "modbus_token.h"

#include <stddef.h>

bool modbus_token_encode(uint32_t tagId, bool isWrite, uint32_t* token) {
  if (token == NULL || tagId > TAG_ID_MAX) return false;
  *token = isWrite ? (tagId | MODBUS_TOKEN_WRITE_BIT) : tagId;
  return true;
}

uint32_t modbus_token_tag_id(uint32_t token) {
  return token & TAG_ID_MAX;
}

bool modbus_token_is_write(uint32_t token) {
  return (token & MODBUS_TOKEN_WRITE_BIT) != 0;
}

modbus_reply_route_t modbus_reply_route_data(bool isWrite, modbus_decode_result_t result) {
  if (isWrite) {
    return result == MODBUS_DECODE_WRITE_ECHO ? MODBUS_REPLY_WRITE_CONFIRMED
                                              : MODBUS_REPLY_WRITE_FAILED;
  }
  return result == MODBUS_DECODE_OK ? MODBUS_REPLY_POST_VALUE : MODBUS_REPLY_POST_FAILURE;
}

modbus_reply_route_t modbus_reply_route_error(bool isWrite) {
  return isWrite ? MODBUS_REPLY_WRITE_FAILED : MODBUS_REPLY_POST_FAILURE;
}

bool modbus_reply_route_posts(modbus_reply_route_t route) {
  return route == MODBUS_REPLY_POST_VALUE || route == MODBUS_REPLY_POST_FAILURE;
}
