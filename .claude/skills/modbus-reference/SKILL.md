---
name: modbus-reference
description: Modbus RTU reference for this gateway - function codes, request/response frame layouts, exception codes, 32-bit word orders, quantities per data type, RS485 timing, and eModbus (ModbusClientRTU) behaviour. Use when touching modbus_service, modbus_codec, protocol_dispatcher, acquisition, or tag Modbus settings.
---

# Modbus RTU reference

## Function codes used by tags

| FC | Name | Object | Request carries | Tag types |
|---|---|---|---|---|
| 01 | Read Coils | 1-bit R/W | addr, qty (bits) | BOOL |
| 02 | Read Discrete Inputs | 1-bit RO | addr, qty | BOOL |
| 03 | Read Holding Registers | 16-bit R/W | addr, qty (regs) | all numeric |
| 04 | Read Input Registers | 16-bit RO | addr, qty | all numeric |
| 05 | Write Single Coil | 1 bit | addr, `0xFF00` (on) / `0x0000` (off) | BOOL |
| 06 | Write Single Register | 16 bit | addr, value | UINT16, INT16 |
| 0F | Write Multiple Coils | bits | addr, qty, byte count, bytes | BOOL arrays |
| 10 | Write Multiple Registers | 16-bit | addr, qty, byte count, regs | 32-bit types, any |

Limits: read up to 2000 bits (FC01/02) or 125 registers (FC03/04); write up to 1968 bits
or 123 registers. Valid slave IDs are 1..247. ID 0 is broadcast: slaves never answer it, so
never read from 0 and treat a missing `slaveId` as a config error, not as 0.

## Frames (as seen by eModbus, without CRC)

```
Read response (01/02/03/04):  [slave][fc][byteCount][data ... byteCount bytes]
                              data starts at offset 3; registers are big-endian
Write echo (05/06):           [slave][fc][addrHi][addrLo][valueHi][valueLo]
Write echo (0F/10):           [slave][fc][addrHi][addrLo][qtyHi][qtyLo]
Exception:                    [slave][fc | 0x80][exceptionCode]
```

Before decoding a read response, check `response.size() >= 3 + expectedBytes` and that
`byteCount` matches the request. Coils/discrete inputs pack 8 bits per byte, LSB first:
bit 0 of data byte 0 is the first requested coil. A BOOL read from a *register* (FC03/04)
is `reg != 0` (or a configured bit), not `byte & 1`.

Write echoes are not values. Do not decode them as reads; report write success or failure
to the requester instead.

Exception codes: 01 illegal function, 02 illegal data address, 03 illegal data value,
04 slave device failure, 05 acknowledge, 06 slave busy, 0A gateway path unavailable,
0B gateway target failed to respond. A timeout (no reply) is different from an exception:
an exception means the slave is alive.

## 32-bit values and word order

Value `0x11223344` (bytes A=11 B=22 C=33 D=44) in two registers:

| Order | reg[0] | reg[1] | Typical devices |
|---|---|---|---|
| ABCD (big-endian) | `0x1122` | `0x3344` | Schneider, many meters |
| CDAB (word swap) | `0x3344` | `0x1122` | Many PLCs/drives, project default |
| BADC (byte swap) | `0x2211` | `0x4433` | Rare |
| DCBA (little-endian) | `0x4433` | `0x2211` | Rare |

FLOAT32 uses the same reordering on the raw IEEE-754 bits, then reinterprets them via a
`union`/`memcpy` (never a pointer cast). Reads and writes must use the same order: both go
through the reorder helpers in `src/modbus_codec.cpp`. Every read reply is decoded by
`modbus_decode_read()` (frame checks, then type and order); do not add another decode path.
Read requests only use FC01-04 (`modbus_is_read_fc()`) and readable types
(`modbus_read_type_supported()`); writes only the combinations in `modbus_write_fc_fits()`.
A non-finite FLOAT32 (NaN, Inf) is not a value: the tag is marked invalid. `test/test_modbus_codec` has reference vectors for all four orders.

Quantity per type: BOOL = 1 bit (FC01/02) or 1 register; UINT16/INT16 = 1; UINT32/INT32/FLOAT32 = 2.
A tag whose `quantity` does not match its type is a config error; reject it at load time.

Addresses in the config are 0-based protocol addresses. "40001" style notation means
holding register 0; subtract the 4xxxx/3xxxx offset and 1.

## RS485 / timing

- Half duplex; DE/RE is driven by the RTS pin given to `ModbusClientRTU(rtsPin)`
  (hardcoded to 21 today; should come from config).
- Frame gap is 3.5 character times (eModbus handles it from the baud rate).
- Response timeout (`timeoutMs`, default 2000) costs that much bus time per dead request.
  Budget: `tags_on_dead_slave × timeout` must stay below the scan interval, otherwise the
  queue grows every scan. Skip or back off slaves that keep timing out.
- One dead slave is not "the network down". Track health per slave.

## eModbus (ModbusClientRTU, v1.7.6)

- `ModbusClientRTU(int8_t rtsPin = -1, uint16_t queueLimit = 100)`.
- `addRequest(token, serverID, fc, ...)` is asynchronous: it queues and returns an `Error`
  immediately (`SUCCESS` or e.g. `REQUEST_QUEUE_FULL`). It is thread-safe on its own.
- The response arrives later in `onDataHandler(ModbusMessage msg, uint32_t token)` or
  `onErrorHandler(Error err, uint32_t token)`, on the eModbus worker task. Treat them as
  callbacks: copy, queue, return.
- `token` is the only link between request and response. Make it unique per request and
  encode the operation (e.g. high bit = write, low bits = tag index + sequence), so a late
  reply to an old request cannot overwrite a newer value.
- `ModbusMessage::get(index, var)` reads big-endian and returns the next index. If the
  value does not fit in the message it silently sets `var = 0` and returns `index`
  unchanged, so a short frame decodes as a valid-looking 0: check `msg.size()` first.
- `get(index, float&, swapRules)` / `add(float, swapRules)` exist, but keep word-order
  handling in `modbus_codec` (host-tested) rather than spreading it into library calls.
- `ModbusError(err)` gives a readable string for logs.
