/*
 * usb_host.c — USB OTG_FS 主机 + MSC（U 盘）适配层
 *
 * 这一层只做三件事：
 *   1. USBH_Init() 把 ST 主机栈挂到 USB_OTG_Core 上；
 *   2. 在任务里轮询 USBH_Process() 推进枚举状态机；
 *   3. 枚举成功后把 U 盘挂成 FatFs 卷 "0:"，拔出时卸载。
 *
 * 底层 READ10/WRITE10 由平台层 usbh_msc_fatfs.c 接到 FatFs 的 disk_* 上，
 * 本文件不直接碰 SCSI 命令。
 */

#include <string.h>
#include "usb_host.h"
#include "os_task.h"
#include "os_debug.h"
#include "os_mutex.h"

#include "usb_bsp.h"
#include "usb_conf.h"
#include "usbh_core.h"
#include "usbh_msc_core.h"
#include "usbh_msc_scsi.h"
#include "usbh_msc_bot.h"
#include "usbh_usr.h"
#include "usb_hcd.h"

#include "ff.h"

/* 主机栈全局实例（usbh_usr.c / usbh_msc_core.c 定义） */
extern USB_OTG_CORE_HANDLE USB_OTG_Core;
extern USBH_HOST           USB_Host;
extern USBH_Usr_cb_TypeDef USR_cb;
extern USBH_Class_cb_TypeDef USBH_MSC_cb;

/* U 盘是 FatFs 物理卷 0，逻辑卷名 "0:" */
#define USB_MSC_VOLUME     "0:"

static FATFS s_usb_fs;
static volatile uint8_t s_mounted = 0;
static os_mutex_t s_fs_lock = NULL;

void usb_fs_lock(void)
{
    if (s_fs_lock != NULL) {
        os_mutex_lock(s_fs_lock);
    }
}

void usb_fs_unlock(void)
{
    if (s_fs_lock != NULL) {
        os_mutex_unlock(s_fs_lock);
    }
}

/* 下面两个在已持有 s_fs_lock 时调用 */
static void usb_mount_locked(void)
{
    FRESULT res;

    if (s_mounted) {
        return;
    }
    res = f_mount(&s_usb_fs, USB_MSC_VOLUME, 1);
    if (res == FR_OK) {
        s_mounted = 1;
        os_printf("usb_host: U-disk mounted on %s\r\n", USB_MSC_VOLUME);
    } else {
        os_printf("usb_host: mount %s fail res=%d\r\n", USB_MSC_VOLUME, (int)res);
    }
}

static void usb_unmount_locked(void)
{
    if (!s_mounted) {
        return;
    }
    f_mount(NULL, USB_MSC_VOLUME, 0);
    s_mounted = 0;
    os_printf("usb_host: U-disk unmounted\r\n");
}

void usb_host_init(void)
{
    /* 先建锁：mount 在任务里做，shell 命令可能同时在读写 */
    os_mutex_init(s_fs_lock);

    USBH_Init(&USB_OTG_Core,
              USB_OTG_FS_CORE_ID,
              &USB_Host,
              &USBH_MSC_cb,
              &USR_cb);
    os_printf("usb_host: USBH_Init done, waiting U-disk...\r\n");
}

void usb_host_task(void *arg)
{
    (void)arg;
    for (;;) {
        /* USBH_Process 和 shell 里的 READ10/WRITE10 会推同一套主机/BOT 状态机，
         * 必须串行。用同一把锁把整个轮询也包进去。 */
        usb_fs_lock();

        USBH_Process(&USB_OTG_Core, &USB_Host);

        if (HCD_IsDeviceConnected(&USB_OTG_Core)) {
            /* MSC GET_CAPACITY 成功后 MSCapacity 非零，枚举进入 class 阶段才挂载 */
            if (USBH_MSC_Param.MSCapacity != 0) {
                usb_mount_locked();
            }
        } else {
            usb_unmount_locked();
        }

        usb_fs_unlock();
        os_sleep_ms(20);
    }
}

int usb_host_mounted(void)
{
    return s_mounted;
}

int usb_host_connected(void)
{
    return HCD_IsDeviceConnected(&USB_OTG_Core) ? 1 : 0;
}

uint32_t usb_host_capacity_sectors(void)
{
    return USBH_MSC_Param.MSCapacity;
}
