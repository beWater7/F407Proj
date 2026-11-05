#!/usr/bin/env python3
"""把 album.bin 用 XMODEM-CRC 发给正在等的板子。

板子串口里先执行 album，然后退出本终端（端口不能同时被两个程序打开），再运行：

    python3 tools/serial/album_send.py /dev/ttyUSB0 album.bin
"""

from __future__ import annotations

import argparse
import struct
import sys
import time
from pathlib import Path

import serial

SOH, EOT, ACK, NAK, CAN = 0x01, 0x04, 0x06, 0x15, 0x18
BLOCK = 128


def crc16(data: bytes) -> int:
    crc = 0
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) if crc & 0x8000 else (crc << 1)
        crc &= 0xFFFF
    return crc


def recv_byte(ser, timeout: float) -> int | None:
    ser.timeout = timeout
    b = ser.read(1)
    return b[0] if b else None


def send(ser, payload: bytes) -> None:
    ser.reset_input_buffer()
    deadline = time.time() + 30
    while time.time() < deadline:
        b = recv_byte(ser, 1.0)
        if b == ord("C"):
            break
    else:
        raise SystemExit("没有收到板子的 'C'。先在串口执行 album，再退出终端跑本脚本。")
    print("[*] handshake OK")

    padded = payload + b"\x1a" * ((-len(payload)) % BLOCK)
    blocks = [padded[i:i + BLOCK] for i in range(0, len(padded), BLOCK)]
    for i, blk in enumerate(blocks, start=1):
        frame = bytes([SOH, i & 0xFF, (~i) & 0xFF]) + blk
        frame += struct.pack(">H", crc16(blk))
        for _ in range(10):
            ser.write(frame)
            b = recv_byte(ser, 20.0)
            if b == ACK:
                break
            if b == CAN:
                raise SystemExit("板子中止了传输")
            print(f"[!] blk {i}: retry", file=sys.stderr)
        else:
            raise SystemExit(f"blk {i}: no ACK")
        if i % 32 == 0 or i == len(blocks):
            print(f"[*] {i}/{len(blocks)}")

    for _ in range(5):
        ser.write(bytes([EOT]))
        b = recv_byte(ser, 20.0)
        if b == ACK:
            print("[*] done")
            return
    raise SystemExit("EOT not ACKed")


def main() -> int:
    ap = argparse.ArgumentParser(description="XMODEM-CRC 发送 album.bin / gif.bin")
    ap.add_argument("port")
    ap.add_argument("blob", type=Path)
    ap.add_argument("--baud", type=int, default=115200)
    args = ap.parse_args()
    payload = args.blob.read_bytes()

    # 板子按首块前 4 字节分流到不同 flash 区，这里先本地校验一次，
    # 避免传半天才被板子 CAN 掉。
    magic = int.from_bytes(payload[:4], "little") if len(payload) >= 8 else 0
    if magic == 0x4D424C41:
        kind = "album"
    elif magic == 0x42464947:
        kind = "gif"
    else:
        raise SystemExit(
            f"{args.blob} 既不是 album.bin（ALBM）也不是 gif.bin（GIFB）"
            f"，首 4 字节 = 0x{magic:08X}"
        )

    print(f"[*] {args.blob} {len(payload)}B ({kind}) -> {args.port}")
    ser = serial.Serial(args.port, args.baud, timeout=1.0)
    try:
        send(ser, payload)
    finally:
        ser.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
