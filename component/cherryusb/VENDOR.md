# CherryUSB（裁剪子集）

本目录只保留 `demos/usb_dev_cherry` 用得到的文件，不是完整仓库。

- 上游：https://github.com/cherry-embedded/CherryUSB
- 版本：1.6.1（见 `VERSION`）
- 许可证：Apache-2.0（见 `LICENSE`）

## 保留的内容

```
core/            usbd_core.c/h, usbh_core.c/h
common/          头文件（配置/描述符/日志/OSAL 接口等）
class/cdc/       usbd_cdc_acm.c/h（设备侧 CDC ACM）
class/msc/       usbd_msc.c/h, usbh_msc.c/h（设备/主机 MSC）
class/hub/       usbh_hub.c/h（主机侧 hub，本 demo 不编译）
osal/            usb_osal_freertos.c
port/dwc2/       usb_dc_dwc2.c, usb_hc_dwc2.c, usb_dwc2_reg.h, usb_dwc2_param.h
```

host 侧文件（`usbh_core.c`、`usbh_hub.c`、`usbh_msc.c`、`usb_hc_dwc2.c`）保留是为了
以后换板子（USB 座直接布到 PB14/PB15）时能直接用；本 demo 的 Makefile 不编译它们。
注意：本板 PA11/PA12（OTG_FS）是 slave-only，CherryUSB host 在这块板子上用不了。

## 没有保留的内容

- `port/dwc2/usb_glue_st.c`：它 `#include "stm32f4xx_hal.h"`，而本工程用标准外设库。
  移植层改为自己写：`platform/stm32f4/drivers/usb_cherry/usb_dc_f407.c`。
- 所有 `demo/`、`docs/`、其它芯片的 port、其它 class。

## 升级注意

1. 覆盖 `core/`、`common/`、`class/`、`osal/`、`port/dwc2/` 后重新编译。
2. 检查 `usb_config.h` 里新版本新增的 `CONFIG_*`（对照上游根目录
   `cherryusb_config_template.h`）。
3. 检查 `usb_osal_freertos.c` 里 `usb_osal_thread_create()` 的优先级映射：
   FreeRTOS 版本是 `configMAX_PRIORITIES - 1 - prio`，即 **prio 越小任务优先级越高**，
   而且 `prio` 必须 ≤ `configMAX_PRIORITIES - 1`（本工程是 7）。
