/**
 * gif_port.c — 从 SPI flash 播放 GIF 帧序列
 *
 * 数据在 SPI flash 的 media 分区，内存里只留当前一帧。
 * 原始打包约 160x123，直接交给 LVGL 做 2.5 倍抗锯齿缩放会把
 * Cortex-M4 吃满，表现为动画一顿一顿。
 *
 * 这里改成：整帧连续读 Flash → 背面缓冲整数 2 倍放大 → 换指针
 * → 整窗一次写屏。循环接缝时最后一帧和第一帧差最大，PARTIAL
 * 条带刷会上下拼成一帧花图；双缓冲 + 整窗直写把这一下去掉。
 */

#include "gif_port.h"

#include "bsp_lcd.h"
#include "flash_manage.h"
#include "hal_flash.h"
#include "hal_board.h"
#include "os_task.h"
#include "os_mutex.h"
#include "os_debug.h"
#include "malloc.h"

#include <string.h>

#define GIF_MAGIC         0x42464947u   /* 'GIFB' */
#define GIF_BASE_IN_MEDIA 0x600000U
#define GIF_MAX_W         168U
#define GIF_MAX_H         136U
#define GIF_MAX_FRAMES    24U
#define GIF_ZOOM          2U

/* 原始一帧：静态放 PSRAM，最大 168x136x2 = 45KB。 */
__EXRAM static uint16_t s_raw[GIF_MAX_W * GIF_MAX_H];

/* SPI 跳板：内部 SRAM。整帧按 4KB 块读，不再按行拆。 */
static uint8_t s_stage[4096];

typedef struct {
    uint32_t magic;
    uint16_t w;
    uint16_t h;
    uint16_t count;
    uint16_t reserved;
    uint32_t off[GIF_MAX_FRAMES];
} gif_hdr_t;

/* 固定头实际是 IHHHH = 12 字节；偏移表紧跟在 reserved 后面。
 * 旧版打包器误把首帧偏移按 16 字节头计算，初始化时兼容修正。 */
#define GIF_HDR_FIXED         12U
#define GIF_LEGACY_HDR_FIXED  16U

static gif_hdr_t      s_hdr;
static lv_image_dsc_t s_dsc;
static uint16_t       s_cur;
static uint8_t        s_ok;
static uint8_t        s_zoom;
static uint32_t       s_base;
static lv_obj_t      *s_img;
static uint16_t      *s_pool[2];
static uint8_t        s_front;
static uint16_t      *s_view;
static uint16_t       s_vw;
static uint16_t       s_vh;

uint16_t gif_width(void)  { return s_vw; }
uint16_t gif_height(void) { return s_vh; }
uint16_t gif_frames(void) { return s_hdr.count; }

static uint32_t gif_flash_base(void)
{
    return spi_flash_table[PART_MEDIA].start_addr + GIF_BASE_IN_MEDIA;
}

/* 整数 2 倍：每个源像素写成 2x2。写到 dest，不碰正在上屏的那一块。 */
static void zoom_copy(uint16_t *dest)
{
    uint16_t w = s_hdr.w;
    uint16_t h = s_hdr.h;
    uint16_t y;

    if (dest == NULL) {
        return;
    }
    if (s_zoom == 1U) {
        memcpy(dest, s_raw, (size_t)w * h * 2U);
        return;
    }

    for (y = 0U; y < h; y++) {
        const uint16_t *src = s_raw + (uint32_t)y * w;
        uint16_t *d0 = dest + (uint32_t)(y * 2U) * s_vw;
        uint16_t *d1 = d0 + s_vw;
        uint16_t x;

        for (x = 0U; x < w; x++) {
            uint16_t p = src[x];
            uint16_t x2 = (uint16_t)(x * 2U);

            d0[x2] = p;
            d0[x2 + 1U] = p;
            d1[x2] = p;
            d1[x2 + 1U] = p;
        }
    }
}

/* 分块写到控件所在矩形。
 * 帧在 PSRAM，屏在 FSMC 另一片选，两者共用 D0..D15。
 * 不能 LCD_RAM = psram[i]：读 PSRAM 的同时写屏，总线会把像素写花，
 * CPU 也会卡在 FSMC 上，ESP8266 的串口应答被冲掉，天气就失败。
 * 每块必须严格按这个顺序：
 *   PSRAM -> 内部 SRAM；设置这一块 LCD 窗口；内部 SRAM -> LCD。
 * 不能设置整帧窗口后在中途 sleep，否则任务切换时的 PSRAM 访问会插进
 * LCD 连续写窗口，实机上常表现为 GIF 尾部闪出随机像素。 */
static int blit_full(void)
{
    lv_area_t a;
    uint32_t w;
    uint32_t h;
    uint32_t rows_per_chunk;
    uint32_t row = 0U;

    if (s_img == NULL || s_view == NULL || LCD_GetWidth() == 0U) {
        return -1;
    }
    lv_obj_get_coords(s_img, &a);
    w = (uint32_t)(a.x2 - a.x1 + 1);
    h = (uint32_t)(a.y2 - a.y1 + 1);
    if (w != (uint32_t)s_vw || h != (uint32_t)s_vh) {
        return -1;
    }

    rows_per_chunk = sizeof(s_stage) / ((uint32_t)s_vw * 2U);
    if (rows_per_chunk == 0U) {
        rows_per_chunk = 1U;
    }
    while (row < h) {
        uint32_t rows = h - row;
        uint32_t pixels;

        if (rows > rows_per_chunk) {
            rows = rows_per_chunk;
        }
        pixels = rows * (uint32_t)s_vw;

        /* 先结束 PSRAM 读取，再开始这一小块 LCD 连续写。 */
        memcpy(s_stage, s_view + row * (uint32_t)s_vw, pixels * 2U);
        LCD_SetWindow((uint16_t)a.x1, (uint16_t)(a.y1 + row),
                      (uint16_t)a.x2, (uint16_t)(a.y1 + row + rows - 1U));
        LCD_WritePixels((const uint16_t *)s_stage, pixels);
        row += rows;
        hal_board_feed_watchdog();
    }
    return 0;
}

static int load_frame(uint16_t idx)
{
    uint32_t bytes;
    uint32_t src;
    uint32_t done = 0U;

    if (idx >= s_hdr.count) {
        return -1;
    }

    bytes = (uint32_t)s_hdr.w * s_hdr.h * 2U;
    src = s_base + s_hdr.off[idx];

    while (done < bytes) {
        uint32_t n = bytes - done;

        if (n > sizeof(s_stage)) {
            n = sizeof(s_stage);
        }
        hal_spi_flash_read(src + done, s_stage, n);
        memcpy((uint8_t *)s_raw + done, s_stage, n);
        done += n;
        if ((done & 0x1FFFU) == 0U) {
            hal_board_feed_watchdog();
        }
    }

    zoom_copy((s_pool[1] != NULL) ? s_pool[s_front ^ 1U] : s_view);
    return 0;
}

static void present_frame(void)
{
    if (s_pool[1] != NULL) {
        s_front ^= 1U;
        s_view = s_pool[s_front];
        s_dsc.data = (const uint8_t *)s_view;
    }
    if (blit_full() != 0 && s_img != NULL) {
        lv_obj_invalidate(s_img);
    }
}

int gif_init(void)
{
    uint8_t  hdr[GIF_HDR_FIXED + GIF_MAX_FRAMES * 4U];
    uint32_t need;
    size_t   view_bytes;

    s_ok = 0U;
    s_view = NULL;
    s_pool[0] = NULL;
    s_pool[1] = NULL;
    s_front = 0U;
    s_zoom = GIF_ZOOM;
    s_base = gif_flash_base();

    hal_spi_flash_read(s_base, hdr, GIF_HDR_FIXED);

    s_hdr.magic    = (uint32_t)hdr[0] | ((uint32_t)hdr[1] << 8) |
                     ((uint32_t)hdr[2] << 16) | ((uint32_t)hdr[3] << 24);
    s_hdr.w        = (uint16_t)(hdr[4] | (hdr[5] << 8));
    s_hdr.h        = (uint16_t)(hdr[6] | (hdr[7] << 8));
    s_hdr.count    = (uint16_t)(hdr[8] | (hdr[9] << 8));
    s_hdr.reserved = 0U;

    if (s_hdr.magic != GIF_MAGIC ||
        s_hdr.w == 0U || s_hdr.w > GIF_MAX_W ||
        s_hdr.h == 0U || s_hdr.h > GIF_MAX_H ||
        s_hdr.count == 0U || s_hdr.count > GIF_MAX_FRAMES) {
        os_printf(KERN_WARN "gif: no valid data at 0x%08lX "
                  "(magic=0x%08lX %ux%u n=%u)\r\n",
                  (unsigned long)s_base, (unsigned long)s_hdr.magic,
                  (unsigned)s_hdr.w, (unsigned)s_hdr.h, (unsigned)s_hdr.count);
        return -1;
    }

    need = s_hdr.count * 4U;
    hal_spi_flash_read(s_base + GIF_HDR_FIXED, hdr, need);
    {
        uint16_t i;
        uint32_t frame_bytes = (uint32_t)s_hdr.w * s_hdr.h * 2U;
        uint8_t legacy;

        for (i = 0U; i < s_hdr.count; i++) {
            s_hdr.off[i] = (uint32_t)hdr[i * 4U] |
                           ((uint32_t)hdr[i * 4U + 1U] << 8) |
                           ((uint32_t)hdr[i * 4U + 2U] << 16) |
                           ((uint32_t)hdr[i * 4U + 3U] << 24);
        }
        legacy = (s_hdr.off[0] ==
                  GIF_LEGACY_HDR_FIXED + (uint32_t)s_hdr.count * 4U);
        if (legacy) {
            for (i = 0U; i < s_hdr.count; i++) {
                s_hdr.off[i] -= GIF_LEGACY_HDR_FIXED - GIF_HDR_FIXED;
            }
            os_printf(KERN_WARN "gif: fixed legacy 16-byte header offsets\r\n");
        }

        /* 帧在文件中必须连续。旧代码会把最后一帧的像素当成偏移；
         * 在这里拒绝异常表，避免再次从 SPI Flash 随机地址读图。 */
        for (i = 0U; i < s_hdr.count; i++) {
            uint32_t expected = GIF_HDR_FIXED +
                                (uint32_t)s_hdr.count * 4U +
                                (uint32_t)i * frame_bytes;
            if (s_hdr.off[i] != expected) {
                os_printf(KERN_WARN "gif: bad frame offset[%u]=0x%08lX, "
                          "expected=0x%08lX\r\n",
                          (unsigned)i, (unsigned long)s_hdr.off[i],
                          (unsigned long)expected);
                return -1;
            }
        }
    }

    s_vw = (uint16_t)(s_hdr.w * s_zoom);
    s_vh = (uint16_t)(s_hdr.h * s_zoom);
    view_bytes = (size_t)s_vw * s_vh * 2U;
    s_pool[0] = (uint16_t *)os_malloc(view_bytes);
    if (s_pool[0] == NULL) {
        /* 堆不够就退回 1:1，总比播不出来强 */
        s_zoom = 1U;
        s_vw = s_hdr.w;
        s_vh = s_hdr.h;
        view_bytes = (size_t)s_vw * s_vh * 2U;
        s_pool[0] = s_raw;
        os_printf(KERN_WARN "gif: no heap for %ux%u view, fallback 1:1\r\n",
                  (unsigned)(s_hdr.w * GIF_ZOOM),
                  (unsigned)(s_hdr.h * GIF_ZOOM));
    } else {
        s_pool[1] = (uint16_t *)os_malloc(view_bytes);
        if (s_pool[1] == NULL) {
            os_printf(KERN_WARN "gif: no heap for 2nd view, single buffer\r\n");
        }
    }
    s_front = 0U;
    s_view = s_pool[0];

    if (load_frame(0U) != 0) {
        if (s_pool[1] != NULL) {
            os_free(s_pool[1]);
            s_pool[1] = NULL;
        }
        if (s_pool[0] != s_raw && s_pool[0] != NULL) {
            os_free(s_pool[0]);
            s_pool[0] = NULL;
        }
        s_view = NULL;
        return -1;
    }
    if (s_pool[1] != NULL) {
        s_front = 1U;
        s_view = s_pool[1];
    }
    s_cur = 0U;

    memset(&s_dsc, 0, sizeof(s_dsc));
    s_dsc.header.magic  = LV_IMAGE_HEADER_MAGIC;
    s_dsc.header.cf     = LV_COLOR_FORMAT_RGB565;
    s_dsc.header.w      = s_vw;
    s_dsc.header.h      = s_vh;
    s_dsc.header.stride = (uint32_t)s_vw * 2U;
    s_dsc.data          = (const uint8_t *)s_view;
    s_dsc.data_size     = (uint32_t)s_vw * s_vh * 2U;

    s_ok = 1U;
    os_printf(KERN_REPORT "gif: %ux%u x%u -> %ux%u, %u frames, base=0x%08lX\r\n",
              (unsigned)s_hdr.w, (unsigned)s_hdr.h, (unsigned)s_zoom,
              (unsigned)s_vw, (unsigned)s_vh,
              (unsigned)s_hdr.count, (unsigned long)s_base);
    return 0;
}

const lv_image_dsc_t *gif_image(void)
{
    return s_ok ? &s_dsc : NULL;
}

void gif_tick(void)
{
    if (!s_ok) {
        return;
    }

    s_cur++;
    if (s_cur >= s_hdr.count) {
        s_cur = 0U;
    }
    if (load_frame(s_cur) != 0) {
        return;
    }
    present_frame();
}

void gif_bind(lv_obj_t *img)
{
    s_img = img;
}
