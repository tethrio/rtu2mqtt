# rtu2mqtt: a reference design for an RS-485 to MQTT gateway

A portable C reference implementation of the design described in the engineering note
[Designing an RS-485 to MQTT gateway for network outages](https://tethrio.com/notes/rs485-gateway-network-outages/).

**Status:** the portable core, a Linux demo gateway, and host and end-to-end tests are complete.
This is reference code for learning and evaluation, not a certified product.

Validation runs on a host with emulated NOR flash and a simulated serial device. An STM32 port
(NUCLEO-F429ZI) builds in CI. Physical RS-485, physical flash, and the STM32 port on a real board
remain untested.

## What it contains

| Module | What it does |
|---|---|
| `modbus_rtu` | CRC-16/MODBUS, Read Holding Registers request builder, response validation (CRC, slave address, function or exception code, byte count), and RTU inter-frame (t3.5) and inter-character (t1.5) timing, including the fixed values above 19,200 baud. |
| `flash_queue` | A store-and-forward queue on NOR-style flash that recovers committed records in simulated power-cut tests. |
| `mqtt_min` | A minimal MQTT 3.1.1 client (CONNECT, PUBLISH at QoS 1 with PUBACK, PINGREQ) over a caller-supplied transport. |
| `port/stm32f429zi/` | The same gateway, bare metal on the NUCLEO-F429ZI: RS-485 on USART2, the queue in internal flash, MQTT over the ST-LINK serial port through `tools/serial_tcp_bridge.py`. Builds in CI; not yet run on a board. See its [README](port/stm32f429zi/README.md). |
| `port/linux/gateway.c` | A demo gateway: polls a Modbus RTU slave, stores readings in the flash queue (backed by a file that behaves like NOR flash), publishes them as JSON over MQTT, and publishes a health message with queue depth, losses, timeouts, CRC errors, and reconnects. |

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

### End-to-end test

`tests/e2e.sh` runs a simulated Modbus slave on a pseudo-terminal, the demo gateway, a local
`mosquitto` broker with persistence, and a subscriber. During the run it stops the broker for
three seconds and later kills the gateway with SIGKILL and restarts it. The test checks that the
subscriber log has no sequence gaps from 1 through the highest sequence received. The verifier
counts duplicates by epoch and sequence for this single-source run. As an example, one run
delivered 96 readings with no gaps and one duplicate (a reading accepted by the broker just
before the hard kill and resent after the restart); the test does not require a duplicate.

Each published reading looks like:

```json
{"src":7,"epoch":1,"seq":42,"t":1796805081123,"tq":1,"regs":[42,43]}
```

## Build and test

Requires a C99 compiler and CMake 3.16 or newer. There are no other dependencies.

```bash
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

The end-to-end test needs Python 3 and the `mosquitto` broker and clients:

```bash
./tests/e2e.sh build
```

To run the tests with the address and undefined-behaviour sanitizers:

```bash
cmake -S . -B build -DCMAKE_C_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer"
```

## Running the demo gateway

```bash
./build/rtu2mqtt-gw --tty /dev/ttyUSB0 --baud 9600 --parity E --slave 1 --start 0 --count 2 \
    --interval-ms 1000 --host 127.0.0.1 --port 1883 --topic site1/gw --flash gw.flash
```

Readings are published to `<topic>/data` and health to `<topic>/health`. For RS-485 adapters,
enable kernel RS-485 direction control (`TIOCSRS485`) or use an adapter with automatic
direction control.

## Porting

The core has no operating-system dependencies. Supply a `fq_flash_t` with `read`, `prog` and
`erase` functions for your flash, and a UART driver that switches the RS-485 driver to receive
after the final stop bit (transmission complete or hardware direction control).

## Licence

MIT. See [LICENSE](LICENSE).

## About

Published by [Tethrio Technologies](https://tethrio.com), embedded firmware and IoT product
engineering. Contact: connect@tethrio.com.

Follow Tethrio on [LinkedIn](https://www.linkedin.com/company/145337401/).
