# 0010. Shared task lifecycle helper and a supervisor task

- **Status:** Accepted
- **Date:** 2026-12-04
- **Related:** ISS-006, ISS-005

## Context

Every service stopped its FreeRTOS task by setting a state flag and returning. The task
noticed only at its next loop check (publisher: after a 20 s `vTaskDelay`), and the loop
tested the module state, which a quick stop→start had already set back to RUNNING. A broker
or Wi-Fi flap therefore left two tasks running for good: duplicate publishes, and the old MQTT
task disconnecting the new session. Starting and stopping was done in the default event
loop's handler, which must not block, so a stop could not simply wait for the task.

Options considered for who waits: (A) let stop() block inside the event handler (blocks
Wi-Fi and every other event during the wait); (B) a supervisor task that receives the
events in order and does stop-then-start, where blocking is allowed.

## Decision

Option B (owner, 2026-12-04).

- One shared helper, `system_task` (system module), owns the lifecycle of every service
  task: stop() waits, bounded (max 60 s), until the task has really exited; start() refuses
  while a task is alive or still stopping; `system_task_wait()` is an interruptible sleep;
  stopping an idle service is SYS_OK. Wake-up uses a semaphore owned by the object, not task
  notifications, so stop() never touches another task's handle (the task may already be
  freed) and the services keep their notification slot. An `alive` flag under a lock decides
  completion, so a stale signal cannot end a stop early. Task functions may simply return.
- `app_event_handler` only forwards events to a queue; a supervisor task (system module)
  is the single caller of start/stop at runtime.

## Consequences

- At most one task per service, whatever the flap pattern; a stop that times out keeps the
  service in "stopping", start keeps refusing, and stop can be retried.
- Each service loop must test `system_task_should_run()`, never its own module state.
- About 200 B of static RAM per service plus one supervisor task.
- The pure phase logic is host-tested; real concurrency is covered by an on-target stress
  test (`test_system_task_target`) and hardware checklist test 4.
- The supervisor is the natural place for the ISS-005 watchdog and boot-loop handling.
