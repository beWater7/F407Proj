# F407Proj

STM32F407 上的产品固件。上电后有三份程序接力：固化在内部 Flash 里的 **boot** 把 **loader** 搬到 SRAM 运行，loader 再决定跳进内部 Flash 的哪一份 **APP**。APP 自己不能从 SPI Flash 取指，所以升级包先落在 SPI 上，由 loader 拷进内部 Flash 再执行。

日常开发用串口工具 `xfer` 发送 `dist/upg.bin`。`boot.bin` 不在这个包里，生产时用 SWD 烧一次。

更早的排障记录在 [`loader/doc/`](loader/doc/README.md)。文档索引在 [`docs/README.md`](docs/README.md)。

## 三份程序

```markdown
| 程序 | 源码 | 跑在哪 | 谁更新它 |
|------|------|--------|----------|
| boot | `boot/` | 内部 Flash `0x08000000`，片内执行 | 不进升级包。换槽模式或改加载逻辑时，SWD 再烧一次 |
| loader | `loader/` | 上电后被拷到 SRAM `0x20000000` 执行 | 在 `upg.bin` 里。SPI 上写两份：`PART_LOADER` 和 `PART_LOADER_BK` |
| APP | `app/` | 内部 Flash 槽内执行 | 网页升级写 SPI 暂存区，重启后 loader 拷进空闲槽。`xfer` 则按包内镜像直接写入对应槽 |
```

F407 的外部 RAM 不能拿来执行指令。APP 体积也放不进 128KB 的内部 SRAM，所以业务程序必须放在内部 Flash。loader 自己很小，可以整段放在 SRAM 里跑，这样它擦写 APP 槽时不用担心擦到自己。

## 上电之后

```mermaid
flowchart TD
    A[上电] --> B["boot：内部 Flash 0x08000000"]
    B --> C["读 SPI PART_LOADER，校验 CRC"]
    C -->|成功| D["拷到 SRAM 0x20000000 并跳转"]
    C -->|失败| E["改读 SPI PART_LOADER_BK"]
    E -->|失败| F["串口 XMODEM 收一份 loader"]
    F -->|再失败| G["校验内部 Flash 里的 APP，能跳就跳"]
    D --> H["loader：读 SPI 上的升级标志"]
    H -->|有待升级| I["把 SPI 里的新 APP 写入空闲槽，校验后再改当前槽"]
    H -->|无待升级| J["按当前槽跳进 APP"]
    I --> J
```

boot 的加载顺序写在 `boot/main.c` 文件头：SPI 主份、SPI 备份、串口兜底、最后直接跳一份合法 APP。loader 跳进 SRAM 之后会把自己的向量表指到 `0x20000000`。芯片复位后的默认向量表在 `0x08000000`，不改的话，中断会进 boot 的向量表。

loader 起来后先看有没有待升级。没有，就按标志里的当前槽跳 APP。当前槽的向量不像一份程序，就改试另一槽。两槽都不合法，停在 loader 的串口命令行，避免跳进擦坏的镜像。复位时按住 KEY1（PA0，按下为高）也会留在这个命令行。

## 内部 Flash 和 SPI

内部 Flash 1MB。双槽是菜单默认值。

```markdown
| 地址 | 双槽 | 单槽 |
|------|------|------|
| `0x08000000` | boot，16KB，只用扇区 0。程序大约 12KB | 同左 |
| `0x08004000` | 直烧标记。扇区 1 有 16KB，分区只登记 256 字节 | 同左 |
| `0x08008000` | APP1，352KB，扇区 2–6，到 `0x08060000` | 唯一的 APP，992KB，用到片尾 `0x08100000` |
| `0x08060000` | APP2，640KB，扇区 7–11，用到片尾 | 被这一份镜像盖住，不再是独立程序 |
```

SPI NOR 16MB。地址以 `app/User/app/flashMng/flash_part_table.c` 为准，板子上的设备树可以覆盖它们。

```markdown
| 分区 | 地址 | 作用 |
|------|------|------|
| `PART_LOADER` | `0x000000`，64KB | boot 每次上电读取的 loader |
| `PART_LOADER_BK` | `0x010000`，64KB | 主份坏了 boot 读这里。升级时先写这份，再写主份 |
| `PART_APP` | `0x020000`，1MB | 网页升级的固件暂存。一次只放一份，正文再扣 4KB 管理头，可用 1020KB |
| `PART_OTA` | `0x120000`，64KB | 升级标志：当前槽、是否待搬运、长度、CRC |
| `PART_WEB` | `0xD00000`，1MB | 管理网页 |
```

APP 链接地址必须和槽一致。APP1 的复位入口在 `0x08008xxx`，不能把这份文件原样拷到 APP2：入口仍然指向 APP1 的地址，loader 会判定这份镜像不合法。双槽打包时 APP2 单独从 `0x08060000` 链接。

## 单槽和双槽

菜单在 `cd app && ./scripts/menuconfig.sh`，选项是 **Dual APP slots**。默认打开。

- **双槽**：APP1 352KB，APP2 640KB。两份不一样大，因为扇区前短后长，分界必须卡在扇区边上。升级只擦正在空闲的那一槽。
- **单槽**：一份程序从 `0x08008000` 链接，长度 992KB，用到片尾。网页升级仍然先放 SPI 的 `PART_APP`；loader 再覆盖内部这一份。992KB 小于暂存正文的 1020KB。

切换这个选项之后要做两件事。第一，重新 `make`，让 `app`、`loader`、`boot` 都按同一套槽长编译。第二，用 SWD 烧一次新的 `boot.bin`。`upg.bin` 里没有 boot。旧 boot 的失败兜底仍可能去跳 `0x08060000`，单槽镜像已经把那里当成自己的中间代码。

槽长写在 `platform/boards/f407zg/flash_map.h`，由 menuconfig 生成的 `app_slot_cfg.h` 决定。演示固件 `demos/` 固定用 APP1 的 256KB 链接脚本，不跟这个菜单走。

## 两条升级路

### 网页升级

APP 把新固件写入 SPI `PART_APP`，校验长度和 CRC，最后才写 `PART_OTA` 的待升级标志，然后重启。标志里的 `active_app` 是**现在正在跑的槽**。loader 据此选择另一槽：

1. 从 SPI 读出暂存镜像，先对源做 CRC。源就不对，清掉标志，继续跑旧槽，这个包不再自动重试。
2. 只擦写空闲槽。写到一半断电：标志还在，旧槽还在，下次上电再搬。
3. 从内部 Flash 读回，CRC 和向量都通过，才把 `active_app` 改成新槽并清掉「待升级」。读失败时不能拿缓冲区里残留的 SPI 数据去对 CRC，否则会把「还没写进去」误判成「已经一致」并把标志清掉。
4. 向量通过但主程序随后崩溃、或不再喂看门狗：标志已经指向新槽，下次仍跳新槽。旧槽的代码还在 Flash 里。复位时按住 KEY1 可进 loader 命令行，再重新升级。自动退回旧槽要等应用自己上报「已经稳定跑起来」，这一步还没有。

看门狗大约 8 秒。擦写和校验过程中会继续喂它，避免一次正常升级把自己复位掉。

### xfer 串口升级

主机：

```bash
make
./tools/xfer/xfer /dev/ttyUSB0 dist/upg.bin
```

`make +web` 额外生成带网页的 `dist/upg_web.bin`。用仓库里刚编出来的 `tools/xfer/xfer`。系统路径上若有旧的 `xfer`，协议可能对不上。

包格式是 24 字节头加四段可选内容：loader、APP1、APP2、网页。魔数 `0x55475023`。xfer 拉一下串口让板子复位，在倒计时里送出 `upgrade`，接着用 YMODEM 把整包交给已经在 SRAM 里运行的 loader。传输中途可以把波特率协商到 460800，失败则回到 115200 重试。细节在 [`tools/README.md`](tools/README.md)。

loader 收到头之后，按包里的长度擦除对应的 APP 槽，再逐段写入。loader 段先进入内存，校验后先写入 SPI `PART_LOADER_BK`，再写入 `PART_LOADER`。因此下一次上电，boot 读到的就是这次包里的 loader。APP 段直接写入 `0x08008000` 和 `0x08060000`。

这条路径和网页升级不同：头一到就会擦掉包里声明的那些槽。传到一半断电，被擦的槽可能已经空了，下次上电进不了 APP，loader 停在命令行。串口还在，把 `upg.bin` 再传一次即可。网页升级不会先擦掉正在运行的槽。

## 失败时板子还在不在

```markdown
| 发生了什么 | 结果 |
|------------|------|
| 网页还在收包，SPI 标志还没写 | 内部正在跑的程序不动 |
| loader 正在把 SPI 镜像写入空闲槽时断电 | 标志保留，下次上电再写；旧槽可启动 |
| 空闲槽写完但 CRC 或向量不对 | 标志保留，这次仍跳旧槽 |
| SPI 里的源 CRC 就不对 | 清掉标志，继续跑旧槽，这个包不自动重试 |
| 新槽向量合法，程序启动后崩溃 | 仍会反复进入新槽。按住 KEY1 复位可进 loader |
| `xfer` 传到一半断电 | 被擦的槽可能为空。loader 命令行还在，重传 `upg.bin` |
| SPI 主份 loader 损坏 | boot 改读 `PART_LOADER_BK`，再不行就等串口 XMODEM。整片 SPI 都坏时，有合法 APP 就直接跳 APP |
| 两槽向量都不合法 | 不跳 APP，停在 loader 命令行 |
```

向量合法只说明两件事：初始栈顶落在内部 SRAM `0x20000000`–`0x20020000`，复位入口是 Thumb 指令并且落在本槽地址范围内。它不表示主程序已经跑过。

## 演示固件

`demos/` 下是独立固件，共用 `platform/` 的板级驱动和 `app/User/app` 的通用运行层，但不带网络 / HTTP / OTA。都烧到 APP1，会顶替产品程序；恢复产品版重烧 `dist/upg.bin`。

```markdown
| 目标 | 产物 | 内容 |
|------|------|------|
| `make demo-lcd` | `dist/lcd_demo.bin` | LVGL 界面、相册、天气 |
| `make demo-digit` | `dist/digit_demo.bin` | 手写数字识别（纯 C 推理） |
| `make demo-lowpower` | `dist/lowpower_demo.bin` | WFI 浅睡和 STOP 模式 |
| `make demo-usb` | `dist/usb_demo.bin` | USB OTG_FS 主机 + U 盘挂载 FatFs |
| `make demo-usbdev` | `dist/usb_dev_cherry.bin` | CherryUSB device：CDC 串口 + 32KB RAM 盘 |
```

USB host 只属于 `demos/usb`。产品 APP 不编 `platform/stm32f4/drivers/usb`，FatFs 的 `diskio.c` 也不再带 USB 分支。细节见 [`demos/usb/README.md`](demos/usb/README.md)。

`demos/usb_dev_cherry` 是单独的 device 演示，用板载 Micro-USB（PA11/PA12），不碰 host 栈，也不需要改链接脚本；细节见 [`demos/usb_dev_cherry/README.md`](demos/usb_dev_cherry/README.md)。
