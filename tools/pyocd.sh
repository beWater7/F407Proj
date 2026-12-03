#!/usr/bin/env bash
# 包装 pyocd：Linux 下强制 hidapiusb + hidraw，识别野火 CMSIS-DAP lite
set -euo pipefail
TOOLS_DIR="$(cd "$(dirname "$0")" && pwd)"
# shellcheck source=env-pyocd.sh
. "$TOOLS_DIR/env-pyocd.sh"

# ~/.zshrc 不把这个 venv 放进 PATH，烧录脚本要自己找得到 pyocd。
if [ -x "${HOME}/pyocd-env/bin/pyocd" ]; then
  export PATH="${HOME}/pyocd-env/bin:${PATH}"
fi

# 烧录类命令默认 --no-wait，避免探针未连接时无限卡在 Waiting...
cmd="${1:-}"
case "$cmd" in
  load|flash|erase|reset|gdbserver|commander)
    has_no_wait=0
    for a in "$@"; do
      if [ "$a" = "-W" ] || [ "$a" = "--no-wait" ]; then
        has_no_wait=1
        break
      fi
    done
    if [ "$has_no_wait" -eq 0 ]; then
      set -- "$1" --no-wait "${@:2}"
    fi
    ;;
esac

if ! command -v pyocd >/dev/null 2>&1; then
  echo "ERROR: 找不到 pyocd。期望在 ~/pyocd-env/bin/pyocd。" >&2
  exit 1
fi

list_out="$(pyocd list 2>&1)" || true
if ! printf '%s\n' "$list_out" | grep -q 'Unique ID'; then
  echo "ERROR: pyOCD 没有列出 CMSIS-DAP。" >&2
  if lsusb -d 0484:a030 >/dev/null 2>&1; then
    echo "  USB 上有 0484:a030，但打不开 hidraw。常见是 /dev/hidraw* 仍为 root:root 600。" >&2
    echo "  处理: pkexec ./localtools/fix-cmsis-dap-udev.sh" >&2
  else
    echo "  lsusb 当前无 0484:a030（野火 fire CMSIS-DAP lite）。" >&2
    echo "  若在 VMware/虚拟机中：把 DAP 的 USB 设备连接到本虚拟机后重试。" >&2
  fi
  printf '%s\n' "$list_out" >&2
  exit 1
fi

exec pyocd "$@"
