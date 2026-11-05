#!/usr/bin/env python3
"""把 GIF 打成 RGB565 帧序列，烧到 SPI media 分区的 gif 区。

为什么要缩到 240 宽、10 帧：
  - 整帧要能在 PSRAM 里放一份（LVGL 的 image 源必须常驻内存），
    PSRAM 只剩约 100KB 可用。
  - 240x186x2 = 89280 B，正好放下。
  - 每帧 100ms，10 帧 = 1 秒循环。

输出格式（小端）::

    magic 'GIFB' (4)
    uint16 width
    uint16 height
    uint16 count
    uint16 reserved
    uint32 offsets[count]     相对文件头
    ...
    每帧 width*height*2 字节 RGB565

用法::

    python3 tools/pack/mk_gif.py -o gif.bin in.gif
    python3 tools/pack/mk_gif.py -o gif.bin --width 240 --frames 10 in.gif

烧录：XMODEM 发送（串口命令 `gif`），写到 media 分区内的 gif 偏移。
"""

from __future__ import annotations

import argparse
import struct
import sys
from pathlib import Path

MAGIC = 0x42464947  # 'GIFB'
# media 分区从 0x170000 开始，相册从 +0x1000 起。
# gif 放在 media 的 +6MB，给相册留 6MB，互不干扰。
GIF_OFFSET_IN_MEDIA = 0x600000
MEDIA_BASE = 0x170000


def rgb565(r: int, g: int, b: int) -> int:
    return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3)


def main() -> int:
    ap = argparse.ArgumentParser(description="GIF -> RGB565 帧序列")
    ap.add_argument("gif", type=Path)
    ap.add_argument("-o", "--out", type=Path, default=Path("gif.bin"))
    ap.add_argument("--width", type=int, default=240, help="缩放后宽度，默认 240")
    ap.add_argument("--frames", type=int, default=10, help="最多保留几帧")
    args = ap.parse_args()

    try:
        from PIL import Image, ImageSequence
    except ImportError:
        print("需要 Pillow: pip install pillow", file=sys.stderr)
        return 1

    im = Image.open(args.gif)
    w_src, h_src = im.size
    w = args.width
    if w > 440:
        w = 440
    h = max(1, int(h_src * w / w_src))

    raw_frames = []
    for i, frame in enumerate(ImageSequence.Iterator(im)):
        if i >= args.frames:
            break
        f = frame.convert("RGB").resize((w, h), Image.Resampling.LANCZOS)
        rgb = f.tobytes()
        raw = bytearray(w * h * 2)
        o = 0
        for k in range(0, len(rgb), 3):
            v = rgb565(rgb[k], rgb[k + 1], rgb[k + 2])
            raw[o] = v & 0xFF
            raw[o + 1] = (v >> 8) & 0xFF
            o += 2
        raw_frames.append(bytes(raw))

    if not raw_frames:
        print("GIF 里没有可用的帧", file=sys.stderr)
        return 1

    n = len(raw_frames)
    # <IHHHH> 是 12 字节，offsets 紧跟在 reserved 后面。
    # 旧版误写成 16，导致所有帧偏移多 4 字节；固件虽兼容旧包，
    # 新生成的数据必须使用真实头长度。
    hdr_sz = 12 + 4 * n
    offs = []
    cur = hdr_sz
    for fr in raw_frames:
        offs.append(cur)
        cur += len(fr)

    blob = bytearray()
    blob += struct.pack("<IHHHH", MAGIC, w, h, n, 0)
    for off in offs:
        blob += struct.pack("<I", off)
    for fr in raw_frames:
        blob += fr

    args.out.write_bytes(blob)
    print(f"[+] {args.gif.name}: {w_src}x{h_src} -> {w}x{h}, {n} frames")
    print(f"[+] each frame {w * h * 2} B, total {len(blob)} B")
    print(f"[+] 烧到 SPI 绝对地址 0x{MEDIA_BASE + GIF_OFFSET_IN_MEDIA:06X}"
          f"（media 分区 +0x{GIF_OFFSET_IN_MEDIA:X}）")
    print("[+] 或者走串口命令 `gif` 用 XMODEM 发送")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
