/*
 * usb_dev.c — CherryUSB device 演示：CDC ACM（虚拟串口）+ MSC（RAM 磁盘）
 *
 * 硬件：霸天虎 V2 的 Micro-USB 口，PA11/PA12（OTG_FS，12 Mbps）。
 *       该口和板上的 USB HOST Type-A 共用 D+/D-，做 device 时 HOST 口不能插东西。
 *
 * 为什么是 device 而不是 host：
 *   CherryUSB 的 DWC2 host 驱动要求控制器支持 internal DMA，F407 只有 OTG_HS
 *   （PB14/PB15）满足；本板 PB14/PB15 接的是 WM8978 音频，USB 座也没引过去。
 *   详见 demos/usb/README.md 的说明。
 *
 * MSC 后端是一块 32 KB 的 RAM 盘（64 x 512 B），不碰 SPI Flash 分区，
 * 电脑端第一次打开会提示格式化，格式化后即可正常读写，掉电丢失。
 */

#include <stdint.h>
#include <stdbool.h>
#include <string.h>

#include "stm32f4xx.h"
#include "os_debug.h"
#include "usb_dev_cherry.h"
#include "usb_config.h"

#include "usbd_core.h"
#include "usbd_cdc_acm.h"
#include "usbd_msc.h"

/* ---------------- 端点分配 ----------------
 * F407 的 OTG_FS 只有 EP0 + 3 组双向端点，所以 IN 只能用 0x81/0x82/0x83，
 * OUT 只能用 0x01/0x02/0x03。这里正好用满：
 *   EP1 IN  CDC interrupt
 *   EP1 OUT CDC bulk out
 *   EP2 IN  CDC bulk in
 *   EP2 OUT MSC bulk out
 *   EP3 IN  MSC bulk in
 */
#define CDC_INT_EP   0x81
#define CDC_OUT_EP   0x01
#define CDC_IN_EP    0x82
#define MSC_OUT_EP   0x02
#define MSC_IN_EP    0x83

#define USBD_VID           0x0483
#define USBD_PID           0x5742
#define USBD_MAX_POWER     100
#define USBD_LANGID_STRING 1033

#define USB_CONFIG_SIZE (9 + CDC_ACM_DESCRIPTOR_LEN + MSC_DESCRIPTOR_LEN)

/* ---------------- RAM 磁盘 ---------------- */
#define MSC_BLOCK_SIZE   512U
#define MSC_BLOCK_COUNT  64U      /* 32 KB */
static uint8_t s_msc_disk[MSC_BLOCK_SIZE * MSC_BLOCK_COUNT];

/* ---------------- 统计 ---------------- */
static volatile uint32_t s_cdc_rx_bytes;
static volatile uint32_t s_cdc_tx_bytes;
static volatile uint32_t s_cdc_dropped;
static volatile uint32_t s_msc_reads;
static volatile uint32_t s_msc_writes;
static volatile uint8_t  s_configured;
static volatile uint8_t  s_dtr;
static volatile uint8_t  s_suspended;

static volatile bool s_cdc_tx_busy;

USB_MEM_ALIGNX static uint8_t s_cdc_rx_buf[256];
USB_MEM_ALIGNX static uint8_t s_cdc_tx_buf[256];

/* ---------------- 描述符 ---------------- */
static const uint8_t device_descriptor[] = {
    USB_DEVICE_DESCRIPTOR_INIT(USB_2_0, 0xEF, 0x02, 0x01,
                               USBD_VID, USBD_PID, 0x0100, 0x01)
};

static const uint8_t config_descriptor_fs[] = {
    USB_CONFIG_DESCRIPTOR_INIT(USB_CONFIG_SIZE, 0x03, 0x01,
                               USB_CONFIG_BUS_POWERED, USBD_MAX_POWER),
    CDC_ACM_DESCRIPTOR_INIT(0x00, CDC_INT_EP, CDC_OUT_EP, CDC_IN_EP,
                            USB_BULK_EP_MPS_FS, 0x02),
    MSC_DESCRIPTOR_INIT(0x02, MSC_OUT_EP, MSC_IN_EP,
                        USB_BULK_EP_MPS_FS, 0x00)
};

static const char *string_descriptors[] = {
    (const char[]){ 0x09, 0x04 },      /* Langid = 0x0409 (en-US) */
    "EmbedFire",                       /* iManufacturer */
    "F407 CherryUSB CDC+MSC",          /* iProduct */
    "F407CHERRY0001",                  /* iSerialNumber */
};

static const uint8_t *device_descriptor_cb(uint8_t speed)
{
    (void)speed;
    return device_descriptor;
}

static const uint8_t *config_descriptor_cb(uint8_t speed)
{
    /* 只有全速；device_quality / other_speed 回 NULL，核心会返回 STALL */
    return (speed == USB_SPEED_FULL) ? config_descriptor_fs : NULL;
}

static const char *string_descriptor_cb(uint8_t speed, uint8_t index)
{
    (void)speed;
    if (index >= (sizeof(string_descriptors) / sizeof(string_descriptors[0]))) {
        return NULL;
    }
    return string_descriptors[index];
}

static const struct usb_descriptor s_usb_desc = {
    .device_descriptor_callback = device_descriptor_cb,
    .config_descriptor_callback = config_descriptor_cb,
    .string_descriptor_callback = string_descriptor_cb,
};

/* ---------------- CDC 回调 ---------------- */
/* 注意：这些回调在 USB 中断上下文执行，只能做 memcpy / 启动下一次传输。 */

static void cdc_bulk_out_cb(uint8_t busid, uint8_t ep, uint32_t nbytes)
{
    (void)ep;

    if (nbytes != 0U) {
        s_cdc_rx_bytes += nbytes;

        if (!s_cdc_tx_busy) {
            uint32_t n = (nbytes > sizeof(s_cdc_tx_buf)) ? sizeof(s_cdc_tx_buf) : nbytes;
            memcpy(s_cdc_tx_buf, s_cdc_rx_buf, n);
            s_cdc_tx_busy = true;
            s_cdc_tx_bytes += n;
            if (usbd_ep_start_write(busid, CDC_IN_EP, s_cdc_tx_buf, n) != 0) {
                s_cdc_tx_busy = false;
            }
        } else {
            s_cdc_dropped++;
        }
    }

    usbd_ep_start_read(busid, CDC_OUT_EP, s_cdc_rx_buf, sizeof(s_cdc_rx_buf));
}

static void cdc_bulk_in_cb(uint8_t busid, uint8_t ep, uint32_t nbytes)
{
    if ((nbytes != 0U) && ((nbytes % usbd_get_ep_mps(busid, ep)) == 0U)) {
        /* 整包结束要补 ZLP，否则主机会一直等 */
        usbd_ep_start_write(busid, ep, NULL, 0);
    } else {
        s_cdc_tx_busy = false;
    }
}

static struct usbd_endpoint s_cdc_out_ep = {
    .ep_addr = CDC_OUT_EP,
    .ep_cb = cdc_bulk_out_cb,
};

static struct usbd_endpoint s_cdc_in_ep = {
    .ep_addr = CDC_IN_EP,
    .ep_cb = cdc_bulk_in_cb,
};

/* ---------------- MSC 回调 ----------------
 * 默认配置下 MSC 在端点回调（中断上下文）里跑，不要在这里打印日志。 */

void usbd_msc_get_cap(uint8_t busid, uint8_t lun, uint32_t *block_num, uint32_t *block_size)
{
    (void)busid;
    (void)lun;

    *block_num = MSC_BLOCK_COUNT;
    *block_size = MSC_BLOCK_SIZE;
}

int usbd_msc_sector_read(uint8_t busid, uint8_t lun, uint32_t sector,
                         uint8_t *buffer, uint32_t length)
{
    uint32_t off = sector * MSC_BLOCK_SIZE;

    (void)busid;
    (void)lun;

    if (off > sizeof(s_msc_disk) || length > (sizeof(s_msc_disk) - off)) {
        return -1;
    }
    memcpy(buffer, &s_msc_disk[off], length);
    s_msc_reads++;
    return 0;
}

int usbd_msc_sector_write(uint8_t busid, uint8_t lun, uint32_t sector,
                          uint8_t *buffer, uint32_t length)
{
    uint32_t off = sector * MSC_BLOCK_SIZE;

    (void)busid;
    (void)lun;

    if (off > sizeof(s_msc_disk) || length > (sizeof(s_msc_disk) - off)) {
        return -1;
    }
    memcpy(&s_msc_disk[off], buffer, length);
    s_msc_writes++;
    return 0;
}

/* ---------------- CDC 类请求（DTR/RTS） ---------------- */
void usbd_cdc_acm_set_dtr(uint8_t busid, uint8_t intf, bool dtr)
{
    (void)busid;
    (void)intf;
    s_dtr = dtr ? 1U : 0U;
}

/* ---------------- 事件 ---------------- */
static void usbd_event_cb(uint8_t busid, uint8_t event)
{
    switch (event) {
        case USBD_EVENT_CONFIGURED:
            s_configured = 1;
            s_cdc_tx_busy = false;
            usbd_ep_start_read(busid, CDC_OUT_EP, s_cdc_rx_buf, sizeof(s_cdc_rx_buf));
            /* 这里在中断上下文，不能 printk；状态由 shell 的 usb 命令查 */
            break;

        case USBD_EVENT_DISCONNECTED:
        case USBD_EVENT_RESET:
            s_configured = 0;
            s_dtr = 0;
            s_cdc_tx_busy = false;
            break;

        case USBD_EVENT_SUSPEND:
            s_suspended = 1;
            break;

        case USBD_EVENT_RESUME:
            s_suspended = 0;
            break;

        default:
            break;
    }
}

/* ---------------- 初始化 ---------------- */
static struct usbd_interface s_intf_cdc_comm;
static struct usbd_interface s_intf_cdc_data;
static struct usbd_interface s_intf_msc;

void usb_dev_init(void)
{
    usbd_desc_register(0, &s_usb_desc);

    /* CDC:通信接口 + 数据接口，端点回调由本文件提供 */
    usbd_add_interface(0, usbd_cdc_acm_init_intf(0, &s_intf_cdc_comm));
    usbd_add_interface(0, usbd_cdc_acm_init_intf(0, &s_intf_cdc_data));
    usbd_add_endpoint(0, &s_cdc_out_ep);
    usbd_add_endpoint(0, &s_cdc_in_ep);

    /* MSC:init_intf 内部会注册它自己的两个端点 */
    usbd_add_interface(0, usbd_msc_init_intf(0, &s_intf_msc, MSC_OUT_EP, MSC_IN_EP));

    /* 必须在调度器启动之后调用：USB 中断里会调用 FreeRTOS 的 FromISR API，
     * 调度器没起来之前中断优先级/临界区状态都不对。 */
    usbd_initialize(0, USB_FS_PERIPH_BASE, usbd_event_cb);

    os_printf("usb_dev: init done (VID:PID %04X:%04X)\r\n", USBD_VID, USBD_PID);
}

/* ---------------- 给 shell 用 ---------------- */
bool usb_dev_configured(void)
{
    return s_configured != 0U;
}

bool usb_dev_suspended(void)
{
    return s_suspended != 0U;
}

bool usb_dev_dtr(void)
{
    return s_dtr != 0U;
}

uint8_t usb_dev_speed(void)
{
    return usbd_get_device_speed(0);
}

void usb_dev_get_stats(usb_dev_stats_t *st)
{
    if (st == NULL) {
        return;
    }
    st->cdc_rx_bytes = s_cdc_rx_bytes;
    st->cdc_tx_bytes = s_cdc_tx_bytes;
    st->cdc_dropped = s_cdc_dropped;
    st->msc_reads = s_msc_reads;
    st->msc_writes = s_msc_writes;
    st->msc_block_count = MSC_BLOCK_COUNT;
    st->msc_block_size = MSC_BLOCK_SIZE;
}

int usb_dev_cdc_send(const uint8_t *data, uint32_t len)
{
    uint32_t pmask;

    if (!s_configured || data == NULL || len == 0U) {
        return -1;
    }
    if (len > sizeof(s_cdc_tx_buf)) {
        return -4;
    }

    /* s_cdc_tx_busy 同时被 USB 中断里的 IN 完成回调和这里访问。
     * 只是一小段标志检查，用 PRIMASK 关中断即可，不必上 FreeRTOS 互斥量。 */
    pmask = __get_PRIMASK();
    __disable_irq();
    if (s_cdc_tx_busy) {
        __set_PRIMASK(pmask);
        return -2;
    }
    /* USB 栈不会拷贝发送缓冲，必须用我们自己的静态 buffer，
     * 否则调用方的栈上数据在函数返回后就被复用了。 */
    memcpy(s_cdc_tx_buf, data, len);
    s_cdc_tx_busy = true;
    s_cdc_tx_bytes += len;
    __set_PRIMASK(pmask);

    if (usbd_ep_start_write(0, CDC_IN_EP, s_cdc_tx_buf, len) != 0) {
        s_cdc_tx_busy = false;
        return -3;
    }
    return 0;
}
