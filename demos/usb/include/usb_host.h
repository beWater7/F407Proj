#ifndef __USB_DEMO_HOST_H__
#define __USB_DEMO_HOST_H__

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* USB host (OTG_FS + MSC) 初始化：在 main 里调用一次。
 * 初始化后必须周期调用 usb_host_task()，枚举和 BOT 传输全靠它推进。 */
void usb_host_init(void);

/* 轮询 USBH_Process，并在 U 盘枚举完成后挂载 FatFs 卷 "0:"。
 * 建议以 20ms 左右的周期在独立任务里跑。 */
void usb_host_task(void *arg);

/* U 盘枚举完成并成功挂载 FatFs 时返回 1 */
int usb_host_mounted(void);

/* USB 设备在位（HCD 层检测）时返回 1 */
int usb_host_connected(void);

/* READ_CAPACITY10 得到的扇区数，0 表示还没枚举完成 */
uint32_t usb_host_capacity_sectors(void);

/* FatFs 没有开 _FS_REENTRANT，挂载/卸载和文件操作必须互斥。
 * 这里用一把全局锁把 USB 轮询任务和 shell 命令隔开：
 * 做 f_open/f_read/f_mount 这类操作前 usb_fs_lock()，结束后 usb_fs_unlock()。 */
void usb_fs_lock(void);
void usb_fs_unlock(void);

#ifdef __cplusplus
}
#endif

#endif /* __USB_DEMO_HOST_H__ */
