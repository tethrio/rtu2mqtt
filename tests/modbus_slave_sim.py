#!/usr/bin/env python3
"""Simulated Modbus RTU slave on a pseudo-terminal, for the end-to-end test.

Prints the pty path, then answers Read Holding Registers (0x03) requests. Register values
are a counter so every reading is distinct. --drop N skips every Nth request (timeout test).
"""
import argparse
import os
import select
import sys
import tty


def crc16(data):
    crc = 0xFFFF
    for b in data:
        crc ^= b
        for _ in range(8):
            crc = (crc >> 1) ^ 0xA001 if crc & 1 else crc >> 1
    return crc


def frame(body):
    c = crc16(body)
    return bytes(body) + bytes([c & 0xFF, c >> 8])


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--slave", type=int, default=1)
    ap.add_argument("--drop", type=int, default=0)
    ap.add_argument("--path-file", required=True)
    args = ap.parse_args()

    master, slave_fd = os.openpty()
    tty.setraw(slave_fd)
    with open(args.path_file, "w") as f:
        f.write(os.ttyname(slave_fd))
    buf = b""
    requests = 0
    counter = 0
    while True:
        r, _, _ = select.select([master], [], [], 1.0)
        if not r:
            continue
        buf += os.read(master, 256)
        while len(buf) >= 8:
            req, buf = buf[:8], buf[8:]
            if crc16(req[:6]) != req[6] | (req[7] << 8) or req[0] != args.slave:
                buf = b""  # resynchronise on a bad frame
                break
            requests += 1
            if args.drop and requests % args.drop == 0:
                continue
            if req[1] != 0x03:
                os.write(master, frame([req[0], req[1] | 0x80, 0x01]))
                continue
            count = (req[4] << 8) | req[5]
            counter += 1
            regs = []
            for i in range(count):
                v = (counter + i) & 0xFFFF
                regs += [v >> 8, v & 0xFF]
            os.write(master, frame([req[0], 0x03, 2 * count] + regs))


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        sys.exit(0)
