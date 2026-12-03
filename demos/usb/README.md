# USB Host 演示

独立固件。OTG_FS 跑主机模式，接 U 盘后自动枚举，并挂成 FatFs 卷 `0:`。
烧到内部 Flash APP1（`0x08008000`，352KB），会盖住产品程序。

这不是产品功能：产品 APP 不再链接 USB 栈，也不改自己的 FatFs `diskio.c`。
USB 相关的实验都放在这里，改坏了不影响 `dist/upg.bin`。

```bash
make demo-usb
./tools/xfer/xfer /dev/ttyUSB0 dist/usb_demo.bin
# 恢复产品版
./tools/xfer/xfer /dev/ttyUSB0 dist/upg.bin
```

## 硬件

- OTG_FS：`PA11`(DM) / `PA12`(DP)，复用为 `AF_OTG1_FS`，全速 12Mbps，内嵌 PHY。
- VBUS：`usb_bsp.c` 的 `USB_OTG_BSP_DriveVBUS` / `ConfigVBUS` 是空函数，板上 5V 常供，没有过流检测引脚。
- OTG_FS 中断：`OTG_FS_IRQHandler` 在 `platform/stm32f4/drivers/usb/usbh_it.c`，抢占优先级 1。它高于 FreeRTOS 的 `configMAX_SYSCALL_INTERRUPT_PRIORITY`(5)，所以该 ISR 里不能调用任何 FreeRTOS API。
- `usb_bsp.c` 用 TIM2 做微秒延时（`TIM2_IRQHandler` 也在 `usbh_it.c`）。产品版的 CPU 统计依赖的时间基曾被它停过，`os_task.c` 里留了注释。

## 命令

串口 115200，8N1。

| 命令 | 作用 |
|------|------|
| `usbhelp` | 命令列表 |
| `usb` | 连接/挂载状态、VID:PID、速度、容量、MSCapacity |
| `df` | U 盘空闲空间（`f_getfree`） |
| `ls [dir]` | 列目录，`d`/`-` 区分目录和文件 |
| `cat <file>` | 打印文本文件，最多 64KB |
| `write <file> <text>` | 覆盖写一个小文本文件 |
| `rm <file>` | 删除文件 |
| `mkdir <dir>` | 建目录 |

路径不带盘符时会自动补 `0:`。

## 代码位置

| 文件 | 内容 |
|------|------|
| `src/main.c` | 启动链、shell 任务、`get_fattime()`、看门狗空闲钩子 |
| `src/usb_host.c` | `USBH_Init` + `USBH_Process` 轮询 + FatFs 挂载/卸载 |
| `src/usb_shell.c` | 上面的命令，以及本 demo 的 `shell_conteol_register()` |
| `platform/stm32f4/drivers/usb/` | ST USB Host 库 2.1.0（OTG 驱动 + Host 核心 + MSC 类） |
| `platform/stm32f4/drivers/usb/usbh_msc_fatfs.c` | 把 SCSI `READ10/WRITE10` 接到 FatFs 的 `disk_*` |

主机侧只编这些文件：`usb_bsp/usb_core/usb_hcd/usb_hcd_int`、`usbh_core/hcs/ioreq/stdreq/usr`、`usbh_msc_core/bot/scsi/fatfs`、`usbh_it`。
`usb_dcd*.c`、`usb_otg.c` 是 device mode 和双角色用的，这里不编。

## 适合拿来学的点

1. **枚举状态机**：`usbh_core.c` 的 `HOST_IDLE → DEV_ATTACHED → 速度检测 → 枚举 → 类请求 → HOST_CLASS`。`usbh_usr.c` 的回调把每一步都打印出来。
2. **控制传输**：`usbh_stdreq.c` 的 `GET_DESCRIPTOR` / `SET_ADDRESS` / `SET_CONFIGURATION`。
3. **BOT 协议**：`usbh_msc_bot.c` 的 CBW/CSW 打包，`usbh_msc_scsi.c` 的 `INQUIRY` / `READ_CAPACITY` / `READ10` / `WRITE10`。
4. **URB 和中断**：`usb_hcd_int.c` 的 `USBH_OTG_ISR_Handler`，以及通道（HC）分配 `usbh_hcs.c`。

## 踩过的坑（都在本 demo 里修好了）

### 1. USB 初始化不能放在 `main()` 里

`usb_host_init()` 必须在调度器启动之后、在任务里调用（本 demo 放在 `demo_main_task`）。

`os_mutex_init()` → `xSemaphoreCreateMutex()` 会进出 FreeRTOS 临界区，而调度器启动前
`uxCriticalNesting` 是 `0xaaaaaaaa` 哨兵值，临界区嵌套退不回来，**BASEPRI 一直保持屏蔽**
（实测 `0x80`）。`hal_cpu_irq_enable()` 只清 `PRIMASK`，清不掉 `BASEPRI`；
`xPortStartScheduler()` 会把两者都归零。所以初始化只能在任务里做。

### 2. ST 库的 TIM2 延时在 OTG 中断里会死锁

ST 原版 `USB_OTG_BSP_mDelay/uDelay` 靠 **TIM2 更新中断**递减计数。但主机端口复位路径
`HCD_Port_ISR() → USB_OTG_ResetPort()` 是**在 OTG_FS 中断里**调 `mDelay()` 的。
TIM2 和 OTG_FS 的抢占优先级都是 1（只有子优先级不同，子优先级不产生抢占），
TIM2 无法打断正在执行的 OTG 中断 → 中断里死等中断 → 约 8 秒后 IWDG 复位。
串口表现：插上 U 盘，打印 `> Device Attached` 后卡住重启。

现在 `usb_bsp.c` 改成 **DWT 周期计数器**延时（`DWT->CYCCNT`），与中断无关，
线程/中断上下文都能用，也不再占用 TIM2。`usbh_it.c` 里的 `TIM2_IRQHandler` 一并删了。

### 3. `USBH_Process()` 必须和文件 I/O 串行

枚举/挂载走 `usb_host_task` 的 `USBH_Process()`，而 `disk_read/write` 又自己驱动
`USBH_MSC_Read10/Write10 + HandleBOTXfer`。两边会推同一套 BOT 状态机，并发时
读到的目录数据会错乱（表现为 `ls` 把同一批目录项列两遍）。
现在 `USBH_Process` 整段也放在 `usb_fs_lock()` 里，和 shell 的文件操作互斥。

### 4. shell 栈要够大，`FIL` 不能放栈上

FatFs 配置是 `_MAX_SS = 4096`，`FIL` 结构里带 4KB 扇区窗口，`DIR` 里带长文件名缓冲。
最初 shell 任务只给了 2KB 栈，`cat`/`write` 直接踩穿，表现是命令没输出、
目录枚举错乱。现在 shell 栈是 2048 words（8KB），`FIL` 在 `cat`/`write` 里用 `static`。

### 5. `FILINFO` 必须清零

FatFs 开了 `_USE_LFN`，`f_readdir()` 会检查 `fno->lfname`。栈上的 `FILINFO` 没初始化时
`lfname` 是垃圾指针，长文件名会被写进随机地址。`cmd_ls()` 里已经 `memset` 并保持
`lfname = NULL`（所以列表显示 8.3 短文件名）。

### 6. shell 回调的 `arg` 包含命令名

`shell_src.c` 调的是 `func(shellin->cmdline)`，第一个 token 是命令本身。
命令里取参数前要先 `take_token()` 跳过一次（参考 `cmd_ls/cmd_cat`），
产品版的 `shell_control.c` 也是用 `argv[1]` 取第一个参数。

### 7. 命令行最长 35 个字符

`component/shell/shell_src.h` 的 `COMMANDLINE_MAX_LEN = 36`，超过会被截断。
所以 `write <file> <text>` 的 text 很短，只适合做读写验证，不适合传大文件。

## 已知限制

- 不支持 Hub：没有 `usbh_hub.c`，插 hub 会失败，只能直连 U 盘。
- 只有 MSC 类：没有 HID / CDC / Audio。
- `disk_*` 是忙等：`usbh_msc_fatfs.c` 里 `do { READ10; HandleBOTXfer; } while (BUSY)` 会阻塞调用任务；枚举本身靠 `usb_host_task` 20ms 轮询。
- 拔出时序靠 `usb_host_task` 下一拍发现 `HCD_IsDeviceConnected()` 为假后 `f_mount(NULL)`。正在 `cat` 时拔盘，`f_read` 会返回 `FR_DISK_ERR`。
- 只跑全速。HS 需要外接 ULPI PHY，`usb_conf.h` 里 `USE_ULPI_PHY` 默认关。
