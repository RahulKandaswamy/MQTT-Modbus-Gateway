---
name: firmware-conventions
description: Coding rules for this ESP32-S3 gateway firmware (src/, include/) - module lifecycle, FreeRTOS task start/stop, concurrency, callbacks, input validation, memory, error handling, logging. Read before writing or reviewing any firmware code in this repository.
---

# Firmware conventions

The gateway must run unattended for months. Every rule here exists because breaking it
causes a field failure: a hang, a reboot loop, wrong values on the bus, or a dead box that
needs a USB cable. When existing code breaks a rule, it is a known bug, not a precedent.

## 1. Module anatomy

One `src/<module>.cpp` + `include/<module>.h` per service. Public API:

```c
sys_status_t <mod>_init(const <mod>_config_t* cfg);  // once, allocates everything
sys_status_t <mod>_start(void);                       // from INITIALIZED or STOPPED
sys_status_t <mod>_stop(void);                        // from RUNNING, returns when stopped
<mod>_state_t <mod>_get_state(void);
```

- State enum `<MOD>_STATE_DEINITIALIZED / INITIALIZED / RUNNING / STOPPED`. Give each module
  its own numeric range (taken: logger 100, wifi conn 150, wifi 160, wifi internal msgs 170,
  dispatcher 200, acquisition 300, events 400, publisher 500, subscriber 600, mqtt 610/620,
  alert 800, system_task phases 900, supervisor 910). Unique values make logs unambiguous.
- Copy the config struct in `init` (`memcpy`). Pointers inside it (`const char*`) must point
  at memory that lives forever (config_service `strdup`s them).
- All internal state is `static` in the .cpp. No globals shared across modules; expose getters.
- Return `sys_status_t` (`include/system_err.h`). Never ignore a returned status: handle it,
  log it, or propagate it.

## 2. Task lifecycle (the rule most often broken)

`stop()` must not return until the task has really exited, and `start()` must refuse while
an old task is still alive. Setting a flag and returning lets a quick stop→start create two
tasks that share one client/queue (duplicate publishes, the old task disconnecting the new
MQTT session).

Every service task uses the shared helper `include/system_task.h` (ADR 0010); do not
hand-roll handles, run flags or exit semaphores:

```c
static system_task_t gTask;                 // system_task_init(&gTask) once, in mod_init

static void task(void*) {
  while (system_task_should_run(&gTask)) {  // NOT the module state: it is RUNNING again
                                            // after a quick stop->start
    // block on a queue with a SHORT timeout (<= 1000 ms), or sleep with:
    if (!system_task_wait(&gTask, pdMS_TO_TICKS(intervalMs))) break;  // interruptible
  }
  // cleanup owned by the task itself (e.g. client disconnect), then just return
}

sys_status_t mod_start(void) {   // from INITIALIZED or STOPPED
  sys_status_t st = system_task_start(&gTask, task, "mod", 4096, 5, 1, NULL);
  if (st == SYS_OK) state = RUNNING;           // INVALID_STATE while an old task lives
  return st;
}

sys_status_t mod_stop(void) {    // stopping a stopped service is SYS_OK (no-op)
  sys_status_t st = system_task_stop(&gTask, STOP_TIMEOUT_MS);
  if (st == SYS_OK) state = STOPPED;           // on SYS_ERR_TIMEOUT keep a state from
  return st;                                   // which stop() can be called again
}
```

- `STOP_TIMEOUT_MS` > the longest single loop iteration (queue timeout + one unit of work).
  A task blocked in its own queue receive is not woken by stop(); keep that timeout short.
- Only the supervisor task calls start/stop at runtime (never event handlers, callbacks,
  ISRs or the task itself): stop() blocks up to its timeout. Event handlers only call
  `system_supervisor_notify()` (ADR 0011).
- Never `vTaskDelete(otherTask)` on a task that may hold a mutex, a client, or a file.
- Long sleeps (`vTaskDelay(publishIntervalMs)`) must be interruptible: use
  `system_task_wait()` with that timeout.
- Stack: 4096 bytes is the default. Large buffers (`mqtt_msg_t` is ~650 B, JSON documents)
  go in static storage or are allocated in `init`, not on the task stack.
  Check headroom with `uxTaskGetStackHighWaterMark` when adding buffers.
- Pin to core 1, priority 5 unless there is a reason; Wi-Fi/lwIP live on core 0.
- Watch every long-running task (ADR 0012): `system_task_set_watch(&gTask, BUDGET_MS)`
  once after `system_task_init()` in `mod_init`. `BUDGET_MS` (>= 3000) covers the longest
  legitimate gap between two beats with a wide margin; define it next to `STOP_TIMEOUT_MS`
  with a one-line reason and `static_assert`s against the waits it covers. Only the task's
  own `system_task_should_run()`, `system_task_wait()` and `system_task_beat()` beat it;
  add `system_task_beat()` after a known long call. A missed budget restarts the gateway.
  Never subscribe a service task to the hardware TWDT (`esp_task_wdt_add`): only the monitor
  is on it.
- A lock another task may hold is taken with a bounded wait (1 s, `SYS_ERR_TIMEOUT`), so a
  hung holder is caught by its own watchdog and the waiter is not blamed.

## 3. Callbacks and event handlers must not block

Code called by another component runs on that component's task:

| Callback | Runs on |
|---|---|
| eModbus `onDataHandler` / `onErrorHandler` | eModbus worker task |
| PsychicMqttClient `onConnect/onMessage/...` | ESP-MQTT task |
| `WiFi.onEvent` handler | Arduino event task |
| `esp_event` handlers (`app_event_handler`) | default event loop task |
| PsychicHttp route handlers | httpd task |

In them: copy the data, `xQueueSend(..., 0)` to your own task, return. No `vTaskDelay`,
no waiting on queues with a timeout, no file system writes, no `esp_restart()` after a
delay (schedule it with a one-shot timer instead). Starting/stopping other services from
the event loop is acceptable only if `stop()` is bounded by a timeout.

Accepted exception (decided for ISS-002): the httpd handlers for `POST /api/config` and
`/api/upload-tags` save synchronously through the config store API. The size is bounded
(16 KB / 256 KB), the portal is the only client, and moving it to a task would add a
second owner for the upload lock. Do not extend this to other callbacks.

## 4. Shared data

- Tag values live in `tag_runtime`. Take `tag_runtime_lock()`, copy out what you need,
  unlock, then do slow work (JSON, MQTT) on the copy.
- State read from other tasks: protect with a `portMUX_TYPE` critical section (see
  `mqtt_get_state`) or make it a single aligned 32-bit `volatile` written by one task only.
- Mutex hold time: microseconds. Never log, publish, or block while holding one.
- Lock order if two are needed: `modbus` → `tag_runtime` → `logger`. Never the reverse.

## 5. Validate everything that comes from outside

Outside = MQTT payloads, HTTP bodies, uploaded files, config files on flash, Modbus
responses, DNS/HTTP downloads.

- Check lengths before copying; always NUL-terminate (`strncpy` + explicit `'\0'`).
- Check ranges before narrowing (`uint16_t` from a JSON number: reject > 65535, don't wrap).
- Check types (`doc["value"].is<float>()`), not just presence.
- Reject, log once, and keep running. A bad input must never crash, reboot, or leave a
  module half-configured.
- Retained MQTT messages are not fresh commands. Never actuate on them unless explicitly
  configured to.

## 6. Configuration and flash

- Writes to LittleFS are atomic: write `<file>.tmp`, `close`, re-open and validate,
  `rename` over the original. Keep a `.bak` of the last good file. For the config files this
  is implemented in `src/config_store.cpp` (`config_save_system`, `config_*_tags_upload`):
  use that API, never open the config paths for writing yourself.
- A missing or invalid config must never stop boot: fall back to defaults and still bring up
  the setup hotspot and portal so the device can be recovered without USB.
- Never return secrets (passwords) from an API; never log them.

## 7. Errors, faults and recovery

- Recoverable error: log, count it, retry with backoff. Unrecoverable (out of memory at
  init): log the reason, persist it (NVS / RTC memory) and restart.
- Every firmware-initiated restart goes through `system_restart(cause, detail)`
  (`system_health.h`): it records why, so the next boot can tell a crash from a planned
  reboot. Never call `esp_restart()` directly; not from an ISR or a critical section.
- Crash loops are handled by the boot record and safe mode (ADR 0012): code in a FIELD boot
  step or service may assume it is not started in safe mode; RECOVERY steps run in safe mode
  too and must never crash on bad input.

## 8. Logging

- `LOG_INFO/WARN/ERROR/DEBUG(MODULE, fmt, ...)` with `#define MODULE "NAME"` at the top.
- Use `%lu` / `%ld` for `uint32_t` / `int32_t` on ESP32 (`%u` triggers warnings).
- No per-message logging in hot paths at INFO (every publish, every Modbus reply); use DEBUG.
  USB-CDC serial blocks when the buffer is full and no host is reading.

## 9. Keep logic testable

Put decisions (parsing, validation, encoding, state transitions, scheduling) in plain
functions that only include `<stdint.h>`, `<stdbool.h>`, `<string.h>` and `tag_types.h`,
so they compile in `pio test -e native`. The `.cpp` with Arduino/FreeRTOS calls becomes a
thin adapter. See the `native-testing` skill.

## 10. Library notes

- ArduinoJson 7: use `JsonDocument` (not `StaticJsonDocument`/`DynamicJsonDocument`) and
  `doc["k"].is<T>()` (not `containsKey`); both old forms are deprecated.
- PsychicMqttClient `onMessage` callback signature is
  `(char* topic, char* payload, int retain, int qos, bool dup)` - retain comes before qos.
- eModbus: see the `modbus-reference` skill.
