#ifndef TAG_REGISTRY_H
#define TAG_REGISTRY_H

#include <Arduino.h>
#include <system_err.h>
#include "tag_types.h"  /* tag_config_t and the tag enums live there */

/* API */
/* Frees all tags currently held (including their name/unit/topic strings)
 * and allocates room for `capacity` tags. capacity 0 = empty registry. */
sys_status_t tag_registry_init(uint16_t capacity);
/* Copies *tag into the registry. On SYS_OK the registry takes ownership of
 * tag->name/unit/topic (malloc'd) and frees them later; on error the caller
 * still owns them. */
sys_status_t tag_registry_add(const tag_config_t* tag);
/* Full 32-bit compare (tag IDs go up to TAG_ID_MAX; a uint16_t parameter
 * truncated them and IDs above 65535 were never found). */
const tag_config_t* tag_find_by_id(uint32_t tagId);
const tag_config_t* tag_find_by_name(const char* name);
const tag_config_t* tag_find_by_topic(const char* topic);
const tag_config_t* tag_get_at(uint16_t index);
uint16_t tag_count();

#endif