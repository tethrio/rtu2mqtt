# rtu2mqtt: a reference design for an RS-485 to MQTT gateway

A portable C reference implementation of the design described in the engineering note
[Designing an RS-485 to MQTT gateway for network outages](https://tethrio.com/notes/rs485-gateway-network-outages/).

**Status:** phase 1. The portable core and its host tests are complete. A Linux demo with an
MQTT client and a simulated Modbus device is planned next. This is reference code for learning
and evaluation, not a certified product.

## What it contains

| Module | What it does |
|---|---|
| `modbus_rtu` | CRC-16/MODBUS, Read Holding Registers request builder, response validation (CRC, slave address, function or exception code, byte count), and RTU inter-frame (t3.5) and inter-character (t1.5) timing, including the fixed values above 19,200 baud. |
| `flash_queue` | A store-and-forward queue on NOR-style flash that recovers after a power cut. |

### Flash queue design

- **Records:** header (length, source, epoch, sequence number), payload, a CRC-32 over the header
  and payload, and a commit word programmed only after the record is written. On restart, only
  committed records with valid bounds and CRC are recovered; an incomplete tail is ignored.
- **Record identity:** source, epoch, and sequence number. The sequence number is recovered from
  flash after a reset and is never reused, even for an append that failed.
- **Acknowledgements:** an append-only checkpoint log in two alternating sectors records the
  acknowledged position. The queue advances only across a contiguous run of acknowledged or
  intentionally discarded records.
- **Overflow policy:** reject new records, or discard the oldest sector. A discard is recorded
  durably in the checkpoint log, with a running loss count, before the sector is erased.

### Tests

- `test_modbus`: CRC reference frame, request building, response validation, and timing values.
- `test_flash_queue`: basic use, thousands of records across wrap-around and reopen, both
  overflow policies with exact loss accounting, and a power-cut sweep. The sweep interrupts a
  workload at every single flash operation (program or erase), for three program
  granularities and several partial-write patterns, then checks after recovery that:
  - every committed, unacknowledged record is recovered, in order and with the correct payload;
  - no acknowledged record reappears;
  - sequence numbers are never reused;
  - the simulated NOR rules were never violated.

## Build and test

Requires a C99 compiler and CMake 3.16 or newer. There are no other dependencies.

```bash
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

To run the tests with the address and undefined-behaviour sanitizers:

```bash
cmake -S . -B build -DCMAKE_C_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer"
```

## Porting

The core has no operating-system dependencies. Supply a `fq_flash_t` with `read`, `prog` and
`erase` functions for your flash, and a UART driver that switches the RS-485 driver to receive
after the final stop bit (transmission complete or hardware direction control).

## Licence

MIT. See [LICENSE](LICENSE).

## About

Published by [Tethrio Technologies](https://tethrio.com), embedded firmware and IoT product
engineering. Contact: connect@tethrio.com.
