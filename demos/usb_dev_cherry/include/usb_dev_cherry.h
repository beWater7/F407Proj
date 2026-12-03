#ifndef __USB_DEV_CHERRY_H__
#define __USB_DEV_CHERRY_H__

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* OTG_FS 基地址（这份裁剪版 CMSIS 头里没有 USB_OTG_FS_PERIPH_BASE） */
#define USB_FS_PERIPH_BASE  0x50000000UL

typedef struct {
    uint32_t cdc_rx_bytes;
    uint32_t cdc_tx_bytes;
    uint32_t cdc_dropped;
    uint32_t msc_reads;
    uint32_t msc_writes;
    uint32_t msc_block_count;
    uint32_t msc_block_size;
} usb_dev_stats_t;

/* 初始化 CherryUSB device（CDC ACM + MSC）。
 * 必须在 FreeRTOS 调度器启动之后调用：内部会创建 EP0 线程。 */
void usb_dev_init(void);

bool    usb_dev_configured(void);
bool    usb_dev_suspended(void);
bool    usb_dev_dtr(void);
uint8_t usb_dev_speed(void);          /* USB_SPEED_*，见 usb_def.h */

void usb_dev_get_stats(usb_dev_stats_t *st);

/* 通过 CDC IN 端点发一段数据。0=已提交；-1 未配置；-2 忙；
 * -3 启动失败；-4 超过内部缓冲(256 B)。 */
int usb_dev_cdc_send(const uint8_t *data, uint32_t len);

#ifdef __cplusplus
}
#endif

#endif /* __USB_DEV_CHERRY_H__ */
