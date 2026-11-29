---
name: native-testing
description: How to write and run host-side unit tests for this firmware with PlatformIO + Unity (pio test -e native) - making a module testable without hardware, test folder layout, fakes, filters per module, and how to report results. Use when adding, running or fixing tests.
---

# Native (host) unit tests

Tests run on the PC with `platformio test -e native`. They compile only the source files
listed in `build_src_filter` of `[env:native]` in `platformio.ini`, without Arduino,
FreeRTOS or ESP-IDF. CI runs the same command on every push (`.github/workflows/ci.yml`).

## Running

```bash
pio test -e native                          # everything
pio test -e native -f test_modbus_codec     # one test folder
pio test -e native -f "test_mqtt*"          # a module (filters are in .claude/modules.json -> tests)
pio test -e native -v                       # verbose: compiler errors and every assertion
```

On this Windows machine `pio` may not be on PATH. Use
`~/.platformio/penv/Scripts/pio.exe` (Git Bash) or
`& "$env:USERPROFILE\.platformio\penv\Scripts\pio.exe"` (PowerShell).
The native build needs a host `gcc`/`g++` (MinGW here). If the compiler is missing or too
old, say so in the report instead of skipping silently; CI (Ubuntu) is the reference.

## Layout

```
test/
  fakes/                      shared stand-ins (millis, queues...), header-only where possible
  test_<module>_<topic>/      one folder = one test executable
    test_main.cpp
```

The folder name must start with `test_` and match the module's filters in
`.claude/modules.json` (e.g. `test_mqtt_payload`, `test_modbus_decode`). Each folder builds
separately, so one failing compile does not hide the others.

Copy the structure of `test/test_modbus_codec/test_main.cpp`:

```cpp
#include <unity.h>
#include "thing_under_test.h"

void setUp(void) {}
void tearDown(void) {}

void test_rejects_oversized_value(void) {
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, parse_u16("70000", &out));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_rejects_oversized_value);
  return UNITY_END();
}
```

Useful asserts: `TEST_ASSERT_EQUAL`, `TEST_ASSERT_EQUAL_HEX16/32`, `TEST_ASSERT_FLOAT_WITHIN`,
`TEST_ASSERT_EQUAL_STRING`, `TEST_ASSERT_TRUE/FALSE`, `TEST_ASSERT_NULL`, `TEST_ASSERT_EQUAL_MEMORY`.
Name tests `test_<what>_<condition>` so a failure line explains itself.

## Making a module testable

Most modules include `<Arduino.h>` or FreeRTOS headers and cannot be compiled on the host.
Do not fake the whole framework. Split the module instead:

1. Move the decisions into `src/<module>_logic.cpp` + `include/<module>_logic.h`
   (or a more specific name: `modbus_decode`, `mqtt_payload`, `wifi_fsm`, `config_parse`).
   That pair may include only `<stdint.h>`, `<stdbool.h>`, `<string.h>`, `<stdio.h>`,
   `<math.h>`, `system_err.h` and `tag_types.h`.
2. Pass in everything the logic needs as parameters (time as a `uint32_t now`, buffers,
   lengths) and return results/status codes. No globals that need hardware.
3. The original `<module>.cpp` calls the logic and does the I/O (queues, sockets, serial).
4. Add the new file to `[env:native]`:
   `build_src_filter = -<*> +<modbus_codec.cpp> +<mqtt_payload.cpp>`
   (this is the only change a module agent may make to `platformio.ini`).
5. Make sure the ESP32 build still compiles: `pio run -e esp32-s3-relay-1ch`.

Good candidates in this codebase: Modbus response decoding + length checks, word-order
codec, subscriber command parsing and range checks, publisher JSON building, Wi-Fi state
machine transitions, config/tag validation, scan scheduling (which tags are due).

ArduinoJson is header-only and can be used on the host if a test needs it; add
`lib_deps = bblanchon/ArduinoJson @ 7.4.3` to `[env:native]` only when the first test needs it.

## What to test

- Every enum value and branch (each word order, each data type, each FSM state).
- Boundaries: 0, max, max+1, negative, empty string, exact buffer size, buffer size + 1.
- Malformed input: wrong JSON type, missing key, truncated Modbus frame, exception response.
- Regressions: when fixing a bug, first write the test that fails on the old code.
- No timing-dependent tests; inject `now` instead of sleeping.

## Reporting

Report the command, the summary line (`N test cases: N succeeded`), and for failures the
`file:line: test_name: message` lines. Never claim tests pass without having run them; if
they could not run, say why.
