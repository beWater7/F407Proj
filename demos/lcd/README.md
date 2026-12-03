# demos/lcd — LVGL 演示固件

独立固件，直接烧到内部 Flash APP1（`0x08008000`，352KB），会顶替产品固件；
恢复产品版重烧 `dist/upg.bin`。

## 构建与烧录

```bash
make demo-lcd        # -> dist/lcd_demo.bin
./tools/xfer/xfer /dev/ttyUSB0 dist/lcd_demo.bin
# 恢复产品固件
./tools/xfer/xfer /dev/ttyUSB0 dist/upg.bin
```

## 界面

| 页面 | 内容 |
|------|------|
| Home | 天气主卡（温度/天气/湿度/风/UV）+ 三天预报 + 三个菜单 |
| Weather | 详细指标 + 三天预报列表 |
| Album | 读 SPI `media` 分区，列图片；“Open gallery”进全屏查看器 |
| About | 硬件/软件信息、PSRAM 余量、串口排障命令提示 |

天气是**演示数据**（编译期常量，见 `src/lv_ui.c` 的 `s_weather`），
这个固件不带网络栈，不会去拉实时天气。

## 组成

| 文件 | 作用 |
|------|------|
| `src/main.c` | 启动：板级初始化 → LCD_Init → 分区表 → shell → LVGL 任务 |
| `src/lv_ui.c` | LVGL 页面与交互 |
| `src/lv_port_disp.c` | 显示端口：PARTIAL 模式，480x40 行缓冲，写 FSMC 屏 |
| `src/lv_port_indev.c` | 输入端口：GT911 轮询 → LVGL 三态 |
| `src/lv_port_mem.c` | LVGL 内存后端：FreeRTOS PSRAM 堆 + 8B 长度头实现 realloc |
| `src/ui.c` | 全屏相册查看器（直绘 + 触控翻页） |
| `src/album.c` | 相册 XMODEM 接收、SPI 元数据查询 |
| `include/lv_conf.h` | LVGL 裁剪配置 |

LVGL 源码在 `component/lvgl`（v9.6.0），由本 demo 的 Makefile 显式编译，
产品固件不参与。

## 资源占用

```text
FLASH:  250024 B / 256 KB   (95.4%)
RAM:     67076 B / 128 KB   (51.2%)
PSRAM:  983296 B / 1020 KB  (94.1%，主要是 FreeRTOS 堆)
```

Flash 只剩约 12KB，继续加功能要先裁剪：

- `lv_conf.h` 只启用 label / button，字体只有 montserrat 14/20（大号温度靠 2x 缩放）
- 未使用默认主题（所有样式在 `lv_ui.c` 里显式设置）
- `bsp_lcd.h` 的 `LCD_ENABLE_NT35510` 为 0，省掉 8.8KB 的 NT35510 初始化表；
  换 NT35510 屏时改回 1

## 串口命令

```text
lcd               重画自检画面
lcd diag / scan   引脚、FSMC、片选排查
lcd dir N         扫描方向 0..7
lcd touch N       触控坐标测试
lcd bl [inv]      背光
album             收 XMODEM 相册（先关串口终端）
album info        相册头信息
album test        写屏路径测试
```
