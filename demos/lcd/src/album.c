#include "lcd_demo.h"
#include "flash_manage.h"
#include "hal_flash.h"
#include "hal_board.h"
#include "core_delay.h"
#include "bsp_usart.h"
#include "FreeRTOS.h"
#include "task.h"
#include <string.h>

#define XM_SOH  0x01
#define XM_EOT  0x04
#define XM_ACK  0x06
#define XM_NAK  0x15
#define XM_CAN  0x18
#define XM_BLK  128
#define ALBUM_MAGIC 0x4D424C41u

static uint8_t s_blk[XM_BLK];
static uint8_t s_sec[4096];

static void txb(uint8_t b)
{
    USART_SendData(DEBUG_USART, b);
    while (USART_GetFlagStatus(DEBUG_USART, USART_FLAG_TXE) == RESET) {
    }
}

/* 读 DR 会自动清 ORE，所以不再单独提供 clear_ore()：
 * 之前那个实现会在 ORE 时多读一次 DR，等于凭空丢掉一个有效字节。 */

static int rxb(uint32_t timeout_ms)
{
    uint32_t start;
    uint32_t lim;
    uint32_t spin = 0U;

    /* 快速路径：字节已经在数据寄存器里，直接取走。
     * 115200 下每字节间隔只有 87us，省掉读 DWT、喂狗、查 ORE 这几步，
     * 能明显降低接收溢出的概率。读 DR 本身就会清 ORE 标志。 */
    if (USART_GetFlagStatus(DEBUG_USART, USART_FLAG_RXNE) != RESET) {
        return (int)(USART_ReceiveData(DEBUG_USART) & 0xFF);
    }

    start = CPU_TS_TmrRd();
    lim = timeout_ms * (SystemCoreClock / 1000u);

    for (;;) {
        if ((++spin & 0x3FFU) == 0U) {
            hal_board_feed_watchdog();
        }
        if (USART_GetFlagStatus(DEBUG_USART, USART_FLAG_RXNE) != RESET) {
            return (int)(USART_ReceiveData(DEBUG_USART) & 0xFF);
        }
        if ((CPU_TS_TmrRd() - start) >= lim) {
            /* 超时前再确认一次，避免边界上刚好到一字节 */
            if (USART_GetFlagStatus(DEBUG_USART, USART_FLAG_RXNE) != RESET) {
                return (int)(USART_ReceiveData(DEBUG_USART) & 0xFF);
            }
            return -1;
        }
    }
}

/* 注意：这里故意没有"等静默"的 drain()。
 * 主机收到 NAK 会立刻重发，任何等静默的清理都会把新帧吃掉，导致永久失步。 */

static uint16_t crc16_xmodem(const uint8_t *p, uint32_t n)
{
    uint16_t crc = 0;

    while (n-- != 0U) {
        uint8_t i;
        crc ^= (uint16_t)(*p++) << 8;
        for (i = 0; i < 8U; i++) {
            if (crc & 0x8000U) {
                crc = (uint16_t)((crc << 1) ^ 0x1021U);
            } else {
                crc = (uint16_t)(crc << 1);
            }
        }
    }
    return crc;
}

/* XMODEM 接收期间不能让其他任务抢 CPU。
 *
 * 原因：串口接收是纯轮询，USART 只有一个字节的接收寄存器。
 * 天气任务和 shell 任务都是 TASK_PRIORITY_NORMAL，FreeRTOS 的 tick
 * 中断一打断，天气任务的 AT 忙等就会占满一个时间片；这期间 USART
 * 收到的字节没人读，直接 ORE 丢掉 —— 表现就是 CRC 随机失败、
 * 主机无限重发同一块。
 *
 * 所以进入 XMODEM 时把当前任务提到最高优先级，退出时恢复。 */
static UBaseType_t s_saved_prio;

static void uart_raw_begin(void)
{
    s_saved_prio = uxTaskPriorityGet(NULL);
    vTaskPrioritySet(NULL, configMAX_PRIORITIES - 1U);

    USART_ITConfig(DEBUG_USART, USART_IT_RXNE, DISABLE);
    USART_ITConfig(DEBUG_USART, USART_IT_IDLE, DISABLE);
    while (USART_GetFlagStatus(DEBUG_USART, USART_FLAG_RXNE) != RESET) {
        (void)USART_ReceiveData(DEBUG_USART);
    }
    usart_tx_quiet = 1;
}

static void uart_raw_end(void)
{
    usart_tx_quiet = 0;
    USART_ITConfig(DEBUG_USART, USART_IT_RXNE, ENABLE);
    USART_ITConfig(DEBUG_USART, USART_IT_IDLE, ENABLE);
    vTaskPrioritySet(NULL, s_saved_prio);
}

static uint32_t album_data_base(uint32_t *cap)
{
    uint32_t base = spi_flash_table[PART_MEDIA].start_addr;
    uint32_t size = spi_flash_table[PART_MEDIA].size;
    if (g_stSpiFlashPart.byManage) {
        base += PARTITION_HEADER_SIZE;
        if (size > PARTITION_HEADER_SIZE) {
            size -= PARTITION_HEADER_SIZE;
        } else {
            size = 0;
        }
    }
    if (cap != NULL) {
        *cap = size;
    }
    return base;
}

static void flush_sec(uint32_t base, uint32_t *off, uint32_t *fill)
{
    if (*fill == 0U) {
        return;
    }
    hal_board_feed_watchdog();
    hal_spi_flash_erase_sector(base + *off);
    hal_spi_flash_write(base + *off, s_sec, *fill);
    *off += *fill;
    *fill = 0;
}

static void write_part_hdr(uint32_t used)
{
    /* 追加一份头，不擦掉上一份。上传过程中断电，长度仍停在旧相册。 */
    hal_board_feed_watchdog();
    (void)spi_part_hdr_store(PART_MEDIA, used);
}

/* 通用 XMODEM-CRC 接收。
 *
 * 关键点（之前卡在 "blk 1 retry" 的原因）：
 * 旧实现在出错后调用 drain()，它一直读到线路静默 40ms。但主机收到 NAK 后
 * 会「立刻」重发，于是 drain() 把刚到的整帧又吃掉，随后必然再次 NAK ——
 * 一旦第一次失败就永久失步。
 *
 * 现在完全不用 drain：出错就只回 NAK，然后继续逐字节扫描，直到遇到 SOH
 * 才开始收新帧。主机重发的帧会被自然同步上。
 *
 * base/cap  目标物理地址与可用容量
 * magic     首块前 4 字节应有的魔数（ALBM / GIFB）
 * hdr_addr  分区管理头地址；0 = 不更新（gif 在 media 分区内部，不能写头）
 */
static int xmodem_to(uint32_t base, uint32_t cap, uint32_t magic_expect,
                     uint32_t hdr_addr)
{
    uint32_t off = 0;
    uint32_t fill = 0;
    uint8_t  expect = 1;
    int      errors = 0;
    int      b;
    uint32_t wait;

    if (cap < 128U) {
        return -1;
    }

    uart_raw_begin();

    /* 握手：反复发 'C'，直到收到 SOH */
    b = -1;
    for (wait = 0; wait < 120U; wait++) {
        int i;
        txb((uint8_t)'C');
        for (i = 0; i < 10; i++) {
            b = rxb(100);
            if (b >= 0) {
                break;
            }
        }
        if (b == XM_SOH || b == XM_CAN) {
            break;
        }
    }
    if (b != XM_SOH) {
        txb(XM_CAN);
        txb(XM_CAN);
        uart_raw_end();
        return -1;
    }

    for (;;) {
        uint8_t  seq;
        uint8_t  seqn;
        int      hi;
        int      lo;
        uint16_t crc;
        uint16_t got;

        /* 等帧头。收到任何非 SOH 字节都直接丢掉再等，不做"等静默"，
         * 这样主机重发时能立刻重新对齐。 */
        b = rxb(3000);
        if (b < 0) {
            if (++errors > 20) {
                break;
            }
            txb(XM_NAK);
            continue;
        }
        if (b == XM_EOT) {
            flush_sec(base, &off, &fill);
            txb(XM_ACK);
            if (hdr_addr != 0U) {
                write_part_hdr(off);
            }
            uart_raw_end();
            return (int)off;
        }
        if (b == XM_CAN) {
            break;
        }
        if (b != XM_SOH) {
            continue;               /* 帧间垃圾/重发残片：继续扫描 */
        }

        {
            int c1 = rxb(1000);
            int c2 = rxb(1000);
            uint32_t k;

            if (c1 < 0 || c2 < 0) {
                txb(XM_NAK);
                continue;
            }
            seq = (uint8_t)c1;
            seqn = (uint8_t)c2;

            for (k = 0; k < XM_BLK; k++) {
                int c = rxb(1000);
                if (c < 0) {
                    break;
                }
                s_blk[k] = (uint8_t)c;
            }
            if (k != XM_BLK) {
                txb(XM_NAK);
                continue;
            }
            hi = rxb(1000);
            lo = rxb(1000);
            if (hi < 0 || lo < 0) {
                txb(XM_NAK);
                continue;
            }
            got = (uint16_t)(((uint16_t)hi << 8) | (uint16_t)lo);
        }

        crc = crc16_xmodem(s_blk, XM_BLK);
        if ((uint8_t)(seq + seqn) != 0xFFU || crc != got) {
            /* 诊断：区分"序号错"和"CRC 错"，能看出是丢字节还是算错 */
            os_printf(KERN_WARN "xmodem: blk %u bad (seq=%02X/%02X got=%04X calc=%04X)\r\n",
                      (unsigned)expect, seq, seqn, got, crc);
            if (++errors > 20) {
                break;
            }
            txb(XM_NAK);
            continue;
        }
        errors = 0;

        if (seq == (uint8_t)(expect - 1U)) {
            txb(XM_ACK);            /* 重复帧：已写过，直接确认 */
            continue;
        }
        if (seq != expect) {
            txb(XM_NAK);
            continue;
        }

        if (off == 0U && fill == 0U) {
            uint32_t magic;
            memcpy(&magic, s_blk, 4);
            if (magic != magic_expect) {
                txb(XM_CAN);
                txb(XM_CAN);
                uart_raw_end();
                return -1;
            }
        }
        if (off + fill + XM_BLK > cap) {
            txb(XM_CAN);
            txb(XM_CAN);
            uart_raw_end();
            return -1;
        }
        memcpy(s_sec + fill, s_blk, XM_BLK);
        fill += XM_BLK;
        if (fill == sizeof(s_sec)) {
            flush_sec(base, &off, &fill);
        }
        expect++;
        txb(XM_ACK);
    }

    txb(XM_CAN);
    txb(XM_CAN);
    uart_raw_end();
    return -1;
}

int lcd_album_xmodem(void)
{
    uint32_t cap;

    (void)album_data_base(&cap);
    return xmodem_to(album_data_base(NULL), cap, ALBUM_MAGIC,
                     spi_flash_table[PART_MEDIA].start_addr);
}

/* gif 固定放在 media 分区 +6MB，给相册留前面 6MB，互不覆盖 */
#define GIF_BASE_IN_MEDIA  0x600000U
#define GIF_MAGIC          0x42464947u   /* 'GIFB' */

int lcd_gif_xmodem(void)
{
    uint32_t media = spi_flash_table[PART_MEDIA].start_addr;
    uint32_t cap   = spi_flash_table[PART_MEDIA].size;

    if (cap <= GIF_BASE_IN_MEDIA + 4096U) {
        return -1;
    }
    return xmodem_to(media + GIF_BASE_IN_MEDIA, cap - GIF_BASE_IN_MEDIA,
                     GIF_MAGIC, 0U);
}

/* ===== 相册元数据（给 LVGL 列表用）=====
 * 头布局与 mk_album.py 一致：
 *   magic(4) count(2) reserved(2) + 10 * { w,h,off,len }(12)
 */
#define ALBUM_MAX_PIC  10

typedef struct {
    uint16_t w;
    uint16_t h;
    uint32_t off;
    uint32_t len;
} album_pic_meta_t;

typedef struct {
    uint32_t         magic;
    uint16_t         count;
    uint16_t         reserved;
    album_pic_meta_t pic[ALBUM_MAX_PIC];
} album_hdr_t;

static int album_read_hdr(album_hdr_t *hdr)
{
    uint32_t base = album_data_base(NULL);

    memset(hdr, 0, sizeof(*hdr));
    hal_spi_flash_read(base, (uint8_t *)hdr, sizeof(*hdr));

    if (hdr->magic != ALBUM_MAGIC || hdr->count == 0U || hdr->count > ALBUM_MAX_PIC) {
        return -1;
    }
    return 0;
}

int lcd_album_count(void)
{
    album_hdr_t hdr;

    return (album_read_hdr(&hdr) == 0) ? (int)hdr.count : 0;
}

int lcd_album_get(int idx, uint16_t *w, uint16_t *h)
{
    album_hdr_t hdr;

    if (idx < 0 || album_read_hdr(&hdr) != 0 || idx >= (int)hdr.count) {
        return -1;
    }
    if (w != NULL) {
        *w = hdr.pic[idx].w;
    }
    if (h != NULL) {
        *h = hdr.pic[idx].h;
    }
    return 0;
}
