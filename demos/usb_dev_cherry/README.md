# CherryUSB device 演示（CDC ACM + MSC）

独立固件。用板载 **Micro-USB**（PA11/PA12，OTG_FS 全速 12 Mbps）把霸天虎 V2
枚举成一个 **复合设备**：

- **CDC ACM**：电脑上多一个 COM 口，发什么回什么（回显）
- **MSC**：电脑上多一个 **32 KB 可移动磁盘**，后端是 RAM，掉电丢失

烧到内部 Flash APP1（`0x08008000`，352 KB），会顶替产品程序。

## 为什么是 device，不是 host

CherryUSB 的 DWC2 **host** 驱动要求控制器支持 internal DMA，STM32F4 上只有
OTG_HS（PB14/PB15）满足。霸天虎 V2 的 USB 座接的是 PA11/PA12（OTG_FS，
slave-only），PB14/PB15 又接到了 WM8978 音频。所以这块板子上 host 只能用 ST 库，
不能换 CherryUSB；device 侧没有这个限制。

详见 [`../usb/README.md`](../usb/README.md)。

## 硬件注意

1. **Micro-USB 和 USB HOST（Type-A）共用 D+/D-**。做 device 时 HOST 口不能插
   U 盘，否则 D+/D- 上会有两个设备在抢。
2. 板上没有 VBUS 检测脚（PA9 是 USART1_TX），所以 glue 里给 DWC2 设了
   `NOVBUSSENS`，插上线就会枚举。
3. 板子用 DC_IN 供电时，Micro-USB 只做数据；用 Micro-USB 供电时注意电流。
   野火底板有防倒灌电路，但接线顺序还是建议先插 Micro-USB 再上 DC_IN。

## 编译 / 烧录

```bash
make demo-usbdev
./tools/xfer/xfer /dev/ttyUSB0 dist/usb_dev_cherry.bin
# 恢复产品版
./tools/xfer/xfer /dev/ttyUSB0 dist/upg.bin
```

单独编译：

```bash
make -C demos/usb_dev_cherry
```

## 电脑端

插上 Micro-USB 后：

| 设备 | 说明 |
|---|---|
| `F407 CherryUSB CDC+MSC` 的 COM 口 | 115200 8N1，随便发字符，会原样回显 |
| 32 KB 可移动磁盘 | 第一次打开会提示"需要格式化"；格式化成 FAT 后即可读写，重启后内容清空 |

串口终端（板载 CH340，USART1，115200）里的命令：

| 命令 | 作用 |
|---|---|
| `usb` | 枚举状态、CDC 收发计数、MSC 读写计数 |
| `usbecho <text>` | 从 CDC 口往电脑发一行 |
| `usbhelp` | 命令列表 |

## 代码位置

| 文件 | 内容 |
|---|---|
| `src/main.c` | 启动链、shell 任务、看门狗空闲钩子 |
| `src/usb_dev.c` | 描述符、CDC/MSC 回调、初始化、统计 |
| `src/usb_dev_shell.c` | 上面的串口命令 |
| `include/usb_config.h` | CherryUSB 工程配置（FIFO/线程/日志） |
| `platform/stm32f4/drivers/usb_cherry/usb_dc_f407.c` | DWC2 device 移植层：PA11/PA12、FIFO 参数、NVIC、DWT 延时 |
| `platform/stm32f4/drivers/usb_cherry/usb_cherry_log.c` | ISR 安全的日志输出（轮询 UART，不走 os_printf 的锁） |
| `component/cherryusb/` | CherryUSB v1.6.1 裁剪子集（Apache-2.0） |

## 关键参数（出问题先看这里）

- **端点分配**：OTG_FS 只有 EP0 + 3 组双向端点，所以 IN 用 `0x81/0x82/0x83`，
  OUT 用 `0x01/0x02`，正好用满。
  - EP1 IN = CDC interrupt，EP1 OUT = CDC bulk out
  - EP2 IN = CDC bulk in，EP2 OUT = MSC bulk out
  - EP3 IN = MSC bulk in
- **FIFO**：FS 核总共 320 words（1280 B）。
  `RX 208 + EP0 16 + EP1 32 + EP2 32 + EP3 32 = 320`。
  改端点或 MPS 时，`usb_dc_f407.c` 里的分配和 `usb_dwc2_param.h` 的参数要一起改。
- **中断优先级**：`NVIC_SetPriority(OTG_FS_IRQn, 6)`，且用 `NVIC_SetPriority()`
  而不是 `NVIC_Init()`。因为工程的 NVIC 分组被 USART/key 改成 Group_1/Group_2，
  `NVIC_Init()` 会按分组重新编码，实际优先级可能变成 1，低于
  `configLIBRARY_MAX_SYSCALL_INTERRUPT_PRIORITY = 5`，USB 中断里调 FreeRTOS
  的 FromISR API 会触发 `configASSERT`。
- **MSC 在中断上下文跑**（没有开 `CONFIG_USBDEV_MSC_THREAD`），所以
  `usbd_msc_sector_read/write` 里不要 `printk`、不要阻塞。
- **CDC 回调也在中断上下文**，回显只在回调里做 `memcpy` + 启动下一次传输。
- **`USB_NOCACHE_RAM_SECTION` 在本工程里定义为空**：F407 没有 D-Cache，
  而且链接脚本里没有 `.noncacheable` 段。

## 已知限制

- 只跑全速 12 Mbps，没有 ULPI PHY。
- MSC 是 32 KB RAM 盘，掉电丢失；没有接 SPI Flash 分区，避免误格式化产品分区。
- CDC 回显是"发什么回什么"，不是第二个 shell。
- Windows 首次使用需要格式化那个 32 KB 磁盘（选 FAT，Windows 会自动用 FAT12；这么小的容量不支持 FAT32/exFAT）。

## 如果枚举不出来

1. 先看板载串口是否打印了 `usb_dev: init done (VID:PID 0483:5742)`。
2. 电脑设备管理器里有没有未知设备：
   - 有未知设备 → 描述符问题，检查 `USB_CONFIG_SIZE` / 端点地址。
   - 什么都没有 → 检查 PA11/PA12 是否被别的地方复用，或 USB 线是不是只能充电。
3. 量 PA11/PA12 对地电压：设备插入后 D+（PA12）应该被内部上拉到约 3.0 V。
4. 串口没有任何输出且 8 秒左右复位 → 看门狗；检查 `usb_dev_init()` 是否
   在任务里调用（不能放 `main()`）。
5. 卡在 `USB_ASSERT` → 用调试器看调用栈，常见是 FIFO 超了 320 words，
   或者 `CONFIG_USBHOST_PSC_PRIO` 小于实际线程 prio（osal 的断言）。
