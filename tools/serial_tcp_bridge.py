#!/usr/bin/env python3
"""Forward bytes between the NUCLEO-F429ZI virtual COM port and an MQTT broker.

The STM32 port speaks MQTT over its ST-LINK serial port. This script opens the serial port and
a TCP connection to the broker and copies bytes both ways. When the broker closes the
connection, the script drops the serial input until the board sends a new CONNECT, then opens
a fresh TCP connection, so each MQTT session on the board maps to one TCP session.

    python3 tools/serial_tcp_bridge.py /dev/ttyACM0 localhost 1883

Needs pyserial (pip install pyserial).
"""
import selectors
import socket
import sys

import serial

MQTT_CONNECT = 0x10


def main() -> int:
    if len(sys.argv) != 4:
        print(__doc__)
        return 2
    port, host, tcp_port = sys.argv[1], sys.argv[2], int(sys.argv[3])
    ser = serial.Serial(port, 115200, timeout=0)
    sock = None
    sel = selectors.DefaultSelector()
    sel.register(ser.fileno(), selectors.EVENT_READ, "serial")
    while True:
        for key, _ in sel.select(timeout=1.0):
            if key.data == "serial":
                data = ser.read(4096)
                if not data:
                    continue
                if sock is None:
                    # A new session starts with CONNECT; anything else belongs to a dead one.
                    start = data.find(bytes([MQTT_CONNECT]))
                    if start < 0:
                        continue
                    data = data[start:]
                    try:
                        sock = socket.create_connection((host, tcp_port), timeout=5)
                    except OSError as exc:
                        print(f"bridge: broker unreachable: {exc}", file=sys.stderr)
                        continue
                    sock.setblocking(False)
                    sel.register(sock, selectors.EVENT_READ, "tcp")
                    print("bridge: connected to broker", file=sys.stderr)
                try:
                    sock.sendall(data)
                except OSError:
                    sel.unregister(sock)
                    sock.close()
                    sock = None
            else:
                try:
                    data = sock.recv(4096)
                except OSError:
                    data = b""
                if data:
                    ser.write(data)
                else:
                    print("bridge: broker closed the connection", file=sys.stderr)
                    sel.unregister(sock)
                    sock.close()
                    sock = None


if __name__ == "__main__":
    sys.exit(main())
