#!/usr/bin/env python3
"""把若干张图打成相册文件，烧到 SPI media 分区的数据区。

media 分区物理起点是 0x170000，前 4KB 是分区管理头。
像素从 0x171000 开始写。这里不再紧邻 dtb 保留区，可以放心放大图。

一整张 480x800 RGB565 是 750KB，media 有 11.5MB，
放 10 张全屏竖图（7.5MB）也够。默认仍缩到最长边 480，想跑满屏用 --long-edge 800。

用法:
  python3 tools/pack/mk_album.py -o album.bin a.jpg b.png
烧录: 把 album.bin 写到 SPI 绝对地址 0x171000（或按串口 album 命令用 XMODEM 发送）。
"""

from __future__ import annotations

import argparse
import struct
import sys
from pathlib import Path

MAGIC = 0x4D424C41  # 'ALBM'
MAX_PIC = 10
# media 分区 = 0xB90000 (11.5625MB)，前 4KB 是分区管理头
SPI_DATA = 0x171000
DATA_MAX = 0xB90000 - 4096
HDR_FMT = "<IHH"  # magic, count, reserved
PIC_FMT = "<HHII"  # w, h, off, len
HDR_SIZE = 8 + 12 * MAX_PIC  # 128，与固件 lcd_album_hdr_t 一致


def rgb565(r: int, g: int, b: int) -> int:
    return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3)


def load_fit(path: Path, long_edge: int):
    try:
        from PIL import Image
    except ImportError:
        print("需要 Pillow: pip install pillow", file=sys.stderr)
        raise SystemExit(1)
    im = Image.open(path).convert("RGB")
    w, h = im.size
    scale = long_edge / max(w, h)
    if scale < 1.0:
        im = im.resize((max(1, int(w * scale)), max(1, int(h * scale))), Image.Resampling.LANCZOS)
    # 面板现在是竖屏 480x800，旧代码把高度卡在 480 会把竖图压成横的。
    # 两个方向都放到 800，让 --long-edge 800 能保留 480x800 全屏竖图。
    if im.size[0] > 800 or im.size[1] > 800:
        im.thumbnail((800, 800), Image.Resampling.LANCZOS)
    return im


def main() -> int:
    p = argparse.ArgumentParser(description="打包 RGB565 相册到 custom 数据区")
    p.add_argument("-o", "--out", type=Path, default=Path("album.bin"))
    p.add_argument("--long-edge", type=int, default=480, help="缩小到这个最长边，默认 480")
    p.add_argument("images", nargs="+", type=Path)
    args = p.parse_args()
    if len(args.images) > MAX_PIC:
        print(f"最多 {MAX_PIC} 张", file=sys.stderr)
        return 1

    pics = []
    blob = bytearray(b"\xff" * HDR_SIZE)
    for path in args.images:
        im = load_fit(path, args.long_edge)
        w, h = im.size
        rgb = im.tobytes()
        raw = bytearray(w * h * 2)
        o = 0
        for i in range(0, len(rgb), 3):
            v = rgb565(rgb[i], rgb[i + 1], rgb[i + 2])
            raw[o] = v & 0xFF
            raw[o + 1] = (v >> 8) & 0xFF
            o += 2
        off = len(blob)
        if off + len(raw) > DATA_MAX:
            print(f"放不下 {path}（已用 {off}，本张 {len(raw)}，上限 {DATA_MAX}）", file=sys.stderr)
            return 1
        pics.append((w, h, off, len(raw)))
        blob += raw
        print(f"[+] {path.name} {w}x{h} {len(raw)}B")

    hdr = struct.pack(HDR_FMT, MAGIC, len(pics), 0)
    for w, h, off, ln in pics:
        hdr += struct.pack(PIC_FMT, w, h, off, ln)
    hdr += b"\x00" * (HDR_SIZE - len(hdr))
    blob[:HDR_SIZE] = hdr
    args.out.write_bytes(blob)
    print(f"[+] {args.out} {len(blob)}B")
    print(f"烧到 SPI 绝对地址 0x{SPI_DATA:06X}（media 分区数据区）；"
          "也可以走串口 album 命令用 XMODEM 发送。")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
