# rtu2mqtt on the NUCLEO-F429ZI

A bare-metal port of the gateway to ST's NUCLEO-F429ZI board (STM32F429ZIT6, Cortex-M4F). It uses
the same portable core as the Linux demo: it polls a Modbus RTU slave, stores each reading in the
power-cut-safe flash queue, and publishes queued readings and a health message as JSON over MQTT.

**Status:** builds with no warnings and runs the core logic that the host tests cover. It has not
yet run on a physical board, so treat the drivers here as untested until that is done.

## Hardware

| Function | Pins | Notes |
|---|---|---|
| RS-485 (Modbus RTU master) | USART2: PD5 TX, PD6 RX, PD4 driver enable | Any 3.3 V transceiver such as a MAX3485; DE and /RE tied together to PD4 |
| MQTT link to the PC | USART3: PD8 TX, PD9 RX | The on-board ST-LINK virtual COM port, 115200 baud |
| Status LEDs | LD1 PB0, LD2 PB7, LD3 PB14 | Green: MQTT session up. Blue: last poll answered. Red: queue error |

The core runs from the 16 MHz internal oscillator, so the port needs no crystal setup.

## Flash queue

The queue uses sectors 17 to 22 of flash bank 2 (6 x 128 KB from 0x08120000). The firmware runs
from bank 1, so programming and erasing the queue does not stall code fetches. Words are programmed
32 bits at a time, which matches the queue's `prog_size` of 4. The STM32F4 flash has no ECC, and
the queue never reprograms a word that is already programmed, so it behaves like the NOR model the
host tests use.

## MQTT over the serial port

The board has no network stack yet. It sends MQTT over the ST-LINK serial port, and
`tools/serial_tcp_bridge.py` on the PC forwards the bytes to a broker:

```console
pip install pyserial
python3 tools/serial_tcp_bridge.py /dev/ttyACM0 localhost 1883
mosquitto_sub -t 'rtu2mqtt/stm32/#' -v
```

The NUCLEO-F429ZI has an Ethernet port; a transport on lwIP is the planned next step and fits the
same `mqtt_io_t` interface.

## Build and flash

```console
sudo apt install gcc-arm-none-eabi stlink-tools
cd port/stm32f429zi
make                       # build/rtu2mqtt-f429zi.elf, .bin and .hex
make flash                 # needs st-flash and the board on USB
make GW_SLAVE=3 GW_COUNT=4 # change the Modbus settings at build time
```

Settings with their defaults: `GW_SLAVE` 1, `GW_START` 0, `GW_COUNT` 2, `GW_BAUD` 9600 with even
parity, `GW_INTERVAL_MS` 1000, `GW_SOURCE` 7. Readings go to `rtu2mqtt/stm32/data` and health to
`rtu2mqtt/stm32/health`.

The board has no synchronised clock, so `t` in each reading is milliseconds since reset and `tq`
is 0. The epoch and sequence number still identify each reading across resets.

## Files

| File | What it does |
|---|---|
| `startup.c`, `stm32f429zi.ld` | Vector table, memory setup, linker script |
| `board.c` | SysTick and microsecond timing, RS-485 with driver enable, interrupt-driven VCP receive |
| `flash_f4.c` | `fq_flash_t` driver for the internal flash queue area |
| `main.c` | The gateway loop, matching `port/linux/gateway.c` |
| `cmsis/` | Unmodified ARM and ST CMSIS headers (Apache-2.0, see `cmsis/README.md`) |
