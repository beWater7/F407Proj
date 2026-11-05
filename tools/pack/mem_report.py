#!/usr/bin/env python3
"""按区域和段汇总固件的静态占用，输出类似 ESP-IDF `idf.py size` 的报告。

ESP-IDF 的 `idf.py size` 做三件事，这里对应实现：

  1. Memory region 表 —— 每个内存区用了多少、上限多少、百分比。
     数据来源是链接脚本的 MEMORY 块 + elf 里每个段的 VMA/LMA。
  2. Total sizes —— 静态 .data / .bss / code / rodata 各多少。
  3. size-files —— 按目标文件（.o / .a 成员）拆开，看谁最占地方。
     数据来源是 GNU ld 的 .map 文件。

为什么用 VMA 和 LMA 两列：片内 Flash 里放的是"要烧进去的字节"，
片内 RAM 里放的是"运行时占的字节"。.data 段两边都算：
它的初值在 Flash（LMA），运行时被拷到 RAM（VMA）。
.bss 只有 VMA，没有 LMA —— 它不占 Flash，上电由启动代码清零。

用法:
  python3 tools/pack/mem_report.py app/build/app1.elf \
      --ld platform/boards/f407zg/link_app1.ld \
      --map app/build/app1.map --top 15
"""

from __future__ import annotations

import argparse
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

# ---------------------------------------------------------------------------
# 链接脚本 MEMORY 块
# ---------------------------------------------------------------------------

MEMORY_BLOCK_RE = re.compile(r"MEMORY\s*\{(.*?)\}", re.S)
MEMORY_ENTRY_RE = re.compile(
    r"^\s*(\w+)\s*(?:\([^)]*\))?\s*:\s*ORIGIN\s*=\s*([^,]+?)\s*,\s*LENGTH\s*=\s*([^\s,}]+)",
    re.M,
)


def parse_num(text: str) -> int:
    text = text.strip()
    m = re.fullmatch(r"0[xX][0-9a-fA-F]+", text)
    if m:
        return int(text, 16)
    m = re.fullmatch(r"(\d+)\s*([KkMmGg]?)", text)
    if not m:
        raise ValueError(f"无法解析数值: {text!r}")
    val = int(m.group(1))
    unit = m.group(2).upper()
    if unit == "K":
        val *= 1024
    elif unit == "M":
        val *= 1024 * 1024
    elif unit == "G":
        val *= 1024 * 1024 * 1024
    return val


def parse_regions(ld_path: Path):
    """返回 [(name, origin, length)]，保持链接脚本里的顺序。"""
    text = ld_path.read_text(encoding="utf-8", errors="replace")
    block = MEMORY_BLOCK_RE.search(text)
    if not block:
        return []
    regions = []
    for m in MEMORY_ENTRY_RE.finditer(block.group(1)):
        regions.append((m.group(1), parse_num(m.group(2)), parse_num(m.group(3))))
    return regions


# ---------------------------------------------------------------------------
# elf 段表（objdump -h：一次拿到 VMA + LMA + 属性）
# ---------------------------------------------------------------------------

OBJDUMP_LINE_RE = re.compile(
    r"^\s*\d+\s+(\S+)\s+([0-9a-fA-F]+)\s+([0-9a-fA-F]+)\s+([0-9a-fA-F]+)\s+([0-9a-fA-F]+)\s+(\S+)"
)


def read_sections(elf: Path, objdump: str):
    """解析 objdump -h，返回 [dict(name,size,vma,lma,flags)]。"""
    out = subprocess.run(
        [objdump, "-h", str(elf)],
        check=True, capture_output=True, text=True,
    ).stdout
    sections = []
    lines = out.splitlines()
    for i, line in enumerate(lines):
        m = OBJDUMP_LINE_RE.match(line)
        if not m:
            continue
        name = m.group(1)
        size = int(m.group(2), 16)
        vma = int(m.group(3), 16)
        lma = int(m.group(4), 16)
        flags = lines[i + 1].strip() if i + 1 < len(lines) else ""
        # 只留真正占内存调试之外的段：全 0 地址的是 .comment/.debug 一类
        sections.append({
            "name": name, "size": size, "vma": vma, "lma": lma, "flags": flags,
        })
    return sections


def region_of(regions, addr: int):
    for name, origin, length in regions:
        if origin <= addr < origin + length:
            return name
    return None


def contains_data(sec) -> bool:
    """NOBITS 段（.bss 这类）没有内容，不占 Flash。"""
    return "CONTENTS" in sec["flags"]


def attrs(sec) -> str:
    f = sec["flags"]
    if "READONLY" not in f:
        return "RW-"
    return "R-X" if "CODE" in f else "R--"


# ---------------------------------------------------------------------------
# map 文件：按目标文件统计
# ---------------------------------------------------------------------------

MAP_ONE_LINE_RE = re.compile(
    r"^\s*([.\w$]+)\s+0x[0-9a-fA-F]+\s+0x([0-9a-fA-F]+)\s+(\S+)\s*$"
)
MAP_TWO_LINE_RE = re.compile(
    r"^\s*0x[0-9a-fA-F]+\s+0x([0-9a-fA-F]+)\s+(\S+)\s*$"
)
MAP_NAME_ONLY_RE = re.compile(r"^\s*([.\w$]+)\s*$")


def classify(section_name: str):
    """把 map 里的输入段名归到 code/rodata/data/bss。"""
    n = section_name.lstrip(".")
    if n.startswith("text") or n in ("init", "fini", "glue_7", "glue_7t",
                                     "vfp11_veneer", "xplat_export", "expoll"):
        return "code"
    if (n.startswith("rodata") or n.startswith("constdata")
            or n.startswith("data.rel.ro") or n.startswith("ARM.extab")
            or n.startswith("ARM.exidx") or n.startswith("eh_frame")):
        return "rodata"
    if n.startswith("data"):
        return "data"
    if n.startswith("bss") or n == "COMMON":
        return "bss"
    return None


def read_map(map_path: Path):
    """返回 {文件: {'code':n,'rodata':n,'data':n,'bss':n}}。

    只在 'Linker script and memory map' 之后统计：它前面的
    'Discarded input sections' 里也有同样的段名和尺寸，那些被丢掉的段
    不算进镜像，地址列是 0。
    """
    stats: dict[str, dict[str, int]] = {}
    pending = None
    started = False
    for raw in map_path.read_text(encoding="utf-8", errors="replace").splitlines():
        if not started:
            if "Linker script and memory map" in raw:
                started = True
            continue

        m = MAP_ONE_LINE_RE.match(raw)
        if m:
            name, size, obj = m.group(1), int(m.group(2), 16), m.group(3)
        else:
            m = MAP_TWO_LINE_RE.match(raw)
            if m and pending is not None:
                name, size, obj = pending, int(m.group(1), 16), m.group(2)
            else:
                m = MAP_NAME_ONLY_RE.match(raw)
                if m:
                    # '*(' 开头的通配符行给出输入段名模板
                    pending = m.group(1).strip("*()")
                continue

        pending = None
        if "/" not in obj and ".o" not in obj and ".a" not in obj:
            continue
        kind = classify(name)
        if kind is None:
            continue
        bucket = stats.setdefault(obj, {"code": 0, "rodata": 0, "data": 0, "bss": 0})
        bucket[kind] += size
    return stats


def short_name(obj: str, root: Path) -> str:
    """build/obj/<仓库相对路径> 或 libc.a(member.o) 都缩短一点。"""
    p = obj.replace("\\", "/")
    m = re.search(r"([\w.+-]+\.a)\(([^)]+)\)", p)
    if m:
        return f"{m.group(1)}({m.group(2)})"
    marker = "build/obj/"
    idx = p.find(marker)
    if idx >= 0:
        return p[idx + len(marker):]
    try:
        rel = Path(p).resolve().relative_to(root)
        return str(rel)
    except (ValueError, OSError):
        return Path(p).name


# ---------------------------------------------------------------------------
# 按符号（函数/变量）拆分：nm
# ---------------------------------------------------------------------------

NM_LINE_RE = re.compile(
    r"^([0-9a-fA-F]+)\s+([0-9a-fA-F]+)\s+([A-Za-z])\s+(\S+)\s*$"
)

# nm 的类型字母 -> 人读的归类
NM_KIND = {
    "t": "code", "T": "code",
    "r": "rodata", "R": "rodata",
    "d": "data", "D": "data", "g": "data", "G": "data",
    "b": "bss", "B": "bss",
    "w": "weak", "W": "weak", "v": "weak", "V": "weak",
}


def read_symbols(elf: Path, nm: str):
    """用 nm 列出带尺寸的符号，按大小从大到小排。"""
    out = subprocess.run(
        [nm, "-S", "-t", "x", "--defined-only", str(elf)],
        check=True, capture_output=True, text=True,
    ).stdout
    syms = []
    for line in out.splitlines():
        m = NM_LINE_RE.match(line)
        if not m:
            continue
        size = int(m.group(2), 16)
        if size == 0:
            continue
        kind = NM_KIND.get(m.group(3), "other")
        syms.append((int(m.group(1), 16), size, kind, m.group(4)))
    syms.sort(key=lambda s: -s[1])
    return syms


# ---------------------------------------------------------------------------
# 输出
# ---------------------------------------------------------------------------

def human(n: int) -> str:
    if n < 1024:
        return f"{n} B"
    if n < 1024 * 1024:
        return f"{n} B ({n / 1024:.1f} KB)"
    return f"{n} B ({n / 1024 / 1024:.2f} MB)"


def kb(n: int) -> str:
    if n % 1024 == 0:
        return f"{n // 1024} KB"
    return f"{n} B"


def main() -> int:
    ap = argparse.ArgumentParser(description="固件静态占用报告（类似 idf.py size）")
    ap.add_argument("elf", type=Path)
    ap.add_argument("--ld", type=Path, required=True, help="链接脚本，读 MEMORY 区域")
    ap.add_argument("--map", type=Path, help="GNU ld 的 .map，用于按文件拆分")
    ap.add_argument("--top", type=int, default=0, help="按文件列出前 N 个（0 = 不列）")
    ap.add_argument("--syms", type=int, default=0, help="按符号列出前 N 个（0 = 不列）")
    ap.add_argument("--prefix", default=os.environ.get("PREFIX", "arm-none-eabi-"),
                    help="工具链前缀，默认 arm-none-eabi-")
    ap.add_argument("--root", type=Path, default=Path.cwd(), help="缩短路径用的仓库根")
    args = ap.parse_args()

    objdump = f"{args.prefix}objdump"
    if shutil.which(objdump) is None:
        print(f"error: 找不到 {objdump}（用 --prefix 指定工具链前缀）", file=sys.stderr)
        return 2
    if not args.elf.exists():
        print(f"error: {args.elf} 不存在，先 make", file=sys.stderr)
        return 2

    regions = parse_regions(args.ld)
    if not regions:
        print(f"error: {args.ld} 里没有 MEMORY 块", file=sys.stderr)
        return 2

    sections = [s for s in read_sections(args.elf, objdump) if s["vma"] != 0]

    # 每个区域：VMA 落在区内 = 运行时占用；LMA 落在区内且有内容 = 烧写占用
    used_run = {name: 0 for name, _, _ in regions}
    used_load = {name: 0 for name, _, _ in regions}
    for s in sections:
        r = region_of(regions, s["vma"])
        if r:
            used_run[r] += s["size"]
        rl = region_of(regions, s["lma"])
        if rl and contains_data(s):
            used_load[rl] += s["size"]

    out = []
    add = out.append

    add("")
    add(f"=== {args.elf} ===")
    add("")
    add("Memory region         Used Size  Region Size  %age Used")
    for name, origin, length in regions:
        used = max(used_run[name], used_load[name])
        pct = (used * 100.0 / length) if length else 0.0
        add(f"  {name:>9}:  {used:>9} B  {kb(length):>10}  {pct:>8.2f}%")
    add("")

    add("Sections:")
    add(f"  {'Region':<6} {'Section':<14} {'Size':>10}  {'Addr(VMA)':<12} {'Load(LMA)':<12} Attr")
    order = {name: i for i, (name, _, _) in enumerate(regions)}
    keyed = sorted(
        sections,
        key=lambda x: (order.get(region_of(regions, x["vma"]), 99), x["vma"]),
    )
    for s in keyed:
        r = region_of(regions, s["vma"]) or "?"
        lma = f"0x{s['lma']:08X}" if contains_data(s) else "-"
        add(f"  {r:<6} {s['name']:<14} {s['size']:>8} B  0x{s['vma']:08X}   {lma:<12} {attrs(s)}")
    add("")

    for name, origin, length in regions:
        if used_run[name] == 0 and used_load[name] == 0:
            continue
        used = max(used_run[name], used_load[name])
        free = length - used
        add(f"{name}: {used} B / {kb(length)} 用掉 {used * 100.0 / length:.1f}%，"
            f"剩 {free} B")
    add("")

    if args.map and args.top > 0:
        stats = read_map(args.map)
        rows = sorted(
            stats.items(),
            key=lambda kv: -(kv[1]["code"] + kv[1]["rodata"] + kv[1]["data"] + kv[1]["bss"]),
        )
        total = {k: 0 for k in ("code", "rodata", "data", "bss")}
        for v in stats.values():
            for k in total:
                total[k] += v[k]
        add(f"Top {min(args.top, len(rows))} 目标文件（共 {len(rows)} 个）：")
        add(f"  {'Size':>8}  {'Code':>8} {'Rodata':>8} {'Data':>8} {'Bss':>8}  File")
        for obj, v in rows[:args.top]:
            tot = v["code"] + v["rodata"] + v["data"] + v["bss"]
            add(f"  {tot:>8}  {v['code']:>8} {v['rodata']:>8} {v['data']:>8} {v['bss']:>8}  "
                f"{short_name(obj, args.root)}")
        grand = sum(total.values())
        add(f"  {grand:>8}  {total['code']:>8} {total['rodata']:>8} {total['data']:>8} "
            f"{total['bss']:>8}  <合计>")
        add("")

    if args.syms > 0:
        nm = f"{args.prefix}nm"
        if shutil.which(nm) is None:
            print(f"warn: 找不到 {nm}，跳过符号表", file=sys.stderr)
        else:
            syms = read_symbols(args.elf, nm)
            add(f"Top {min(args.syms, len(syms))} 符号（共 {len(syms)} 个带尺寸的）：")
            add(f"  {'Size':>8}  {'Region':<6} {'Kind':<6} Symbol")
            for addr, size, kind, name in syms[:args.syms]:
                r = region_of(regions, addr) or "-"
                add(f"  {size:>8}  {r:<6} {kind:<6} {name}")
            add("")

    print("\n".join(out))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
