#ifndef PROTOCOL_DISPATCHER_H
#define PROTOCOL_DISPATCHER_H

#include <Arduino.h>
#include "system_err.h"
#include "tag_registry.h"
#include "tag_runtime.h"

// Define the state of the dispatcher
typedef enum {
  PROTOCOL_DISPATCHER_STATE_DEINITIALIZED = 200,
  PROTOCOL_DISPATCHER_STATE_INITIALIZED = 201,
  PROTOCOL_DISPATCHER_STATE_RUNNING = 202,
  PROTOCOL_DISPATCHER_STATE_STOPPED = 203
} protocol_dispatcher_state_t;

// Define operation types
typedef enum {
  OP_READ,
  OP_WRITE
} protocol_op_t;

// The generic Request sent TO the dispatcher
typedef struct {
  const tag_config_t *tag;
  protocol_op_t operation;
  tag_value_t value; // Only used for OP_WRITE
} protocol_request_t;

// The generic Response returned FROM a protocol service
typedef struct {
  uint32_t tagId;
  sys_status_t status;
  tag_value_t value; // Only valid on successful OP_READ
} protocol_response_t;

/* protocol_dispatcher_post() blocks at most this long while the request queue
 * is full. Callers size their own stop and watchdog budgets on it
 * (acquisition, subscriber). */
#define PROTOCOL_DISPATCHER_POST_WAIT_MS 500u

// APIs
/* Once at boot: creates the request queue and the task object. */
sys_status_t protocol_dispatcher_init(void);
/* From INITIALIZED or STOPPED. Drops requests left in the queue from before the
 * last stop. SYS_ERR_INVALID_STATE while a previous task is still stopping. */
sys_status_t protocol_dispatcher_start(void);
/* Waits (bounded) until the task has exited. SYS_OK also when not running.
 * SYS_ERR_TIMEOUT: task still busy, state stays RUNNING; call stop() again.
 * Only the supervisor / boot code may call start/stop (stop blocks). */
sys_status_t protocol_dispatcher_stop(void);
protocol_dispatcher_state_t protocol_dispatcher_get_state(void);
/* Queue a request (copied). Any task, not from an ISR or a library callback
 * (it may block up to PROTOCOL_DISPATCHER_POST_WAIT_MS).
 * SYS_OK: queued. SYS_ERR_BUSY: queue still full after the wait.
 * SYS_ERR_INVALID_PARAM: request or request->tag NULL.
 * SYS_ERR_INVALID_STATE: task not running (before start, or once stop() was
 * requested). */
sys_status_t protocol_dispatcher_post(const protocol_request_t *request);

#endif