# 低功耗演示

独立固件。用来看两档停法：没事时内核浅睡，以及主动把主时钟停掉。烧到内部 Flash APP1（`0x08008000`，352KB），会盖住产品程序。恢复时重烧 `dist/upg.bin`。

绿灯慢闪表示没有人占用，空闲任务可以执行 WFI。蓝灯表示 `work` 占着名额，内核保持全速。系统节拍仍是 1 毫秒，所以浅睡会被节拍反复叫醒，`stat` 里的 `wfi` 会一直涨。

`stop` 停掉主时钟，灯熄灭。KEY1（PA0，按下为高）把它叫回来。看门狗大约 8 秒必须喂一次，RTC 大约每 2 秒叫醒一次，只喂狗，然后继续停。调试器接着时，内核往往停不下来，量电流要拔掉 SWD。

串口 115200。命令：`help`、`stat`、`hold`、`release`、`sleep 0`、`sleep 1`、`stop`。

```bash
make demo-lowpower
./tools/xfer/xfer /dev/ttyUSB0 dist/lowpower_demo.bin
```
