#include "lcd_demo.h"
#include "bsp_lcd.h"
#include "flash_manage.h"
#include "hal_flash.h"
#include "hal_board.h"
#include "core_delay.h"
#include "os_debug.h"
#include "os_task.h"
#include <string.h>

/* 相册文件魔数 'ALBM'。像素是 RGB565 小端，和 LCD_RAM 的 16 位写一致。 */
#define LCD_ALBUM_MAGIC  0x4D424C41u
#define LCD_ALBUM_MAX    10
#define LCD_UI_BAR_H     32

typedef struct {
    uint16_t w;
    uint16_t h;
    uint32_t off;
    uint32_t len;
} lcd_album_pic_t;

typedef struct {
    uint32_t magic;
    uint16_t count;
    uint16_t reserved;
    lcd_album_pic_t pic[LCD_ALBUM_MAX];
} lcd_album_hdr_t;

/*
 * SPI/PSRAM 到 LCD 的内部 SRAM 跳板。
 * LCD 与 PSRAM 共用 FSMC 数据总线，不能让 LCD_WritePixels() 直接逐像素读取
 * PSRAM，否则 NE4 读和 NE3 写每个像素都换一次片选，实机会出现蓝灰窄条和坏像素。
 */
#define LCD_STAGE_PIXELS 4096U
static uint16_t s_row[LCD_STAGE_PIXELS];
/* 一行源像素的中转缓冲：SPI DMA 只能落内部 SRAM，不能直接写 PSRAM。
 * 面板宽 480，相册单边最大 800，800 像素足够。 */
static uint16_t s_src[800];

static uint32_t album_base(uint32_t *data_size)
{
    uint32_t base = spi_flash_table[PART_MEDIA].start_addr;
    uint32_t size = spi_flash_table[PART_MEDIA].size;

    /* SPI 分区带 4KB 管理头。逻辑偏移 0 在头后面，不在分区起点。 */
    if (g_stSpiFlashPart.byManage) {
        base += PARTITION_HEADER_SIZE;
        if (size > PARTITION_HEADER_SIZE) {
            size -= PARTITION_HEADER_SIZE;
        } else {
            size = 0;
        }
    }
    if (data_size != NULL) {
        *data_size = size;
    }
    return base;
}

static int wait_touch(uint16_t *x, uint16_t *y, uint16_t timeout_s)
{
    uint32_t n;
    uint16_t x2;
    uint16_t y2;
    int k;

    if (!LCD_TouchOK() || timeout_s == 0U) {
        return 0;
    }
    n = (uint32_t)timeout_s * 50U;
    while (n-- != 0U) {
        hal_board_feed_watchdog();
        if (LCD_TouchRead(x, y)) {
            for (k = 0; k < 25; k++) {
                hal_board_feed_watchdog();
                CPU_TS_Tmr_Delay_MS(20);
                if (!LCD_TouchRead(&x2, &y2)) {
                    break;
                }
                *x = x2;
                *y = y2;
            }
            /* 松手再返回，避免一次按下被下一屏立刻吃掉 */
            for (k = 0; k < 15; k++) {
                hal_board_feed_watchdog();
                CPU_TS_Tmr_Delay_MS(20);
                if (!LCD_TouchRead(&x2, &y2)) {
                    break;
                }
            }
            return 1;
        }
        CPU_TS_Tmr_Delay_MS(20);
    }
    return 0;
}

/* 相册查看器的顶部/底部返回热区。
 * 之前的返回条只有 32px 高，整屏都是图片时几乎点不中，
 * 所以这里把它做成 64px，并在底部再留一条同样高的热区。 */
#define LCD_VIEW_BAR_H      64
#define LCD_VIEW_FOOT_H     72

static void draw_view_bar(const char *title, const char *hint)
{
    uint16_t w = LCD_GetWidth();
    uint16_t h = LCD_GetHeight();

    if (w == 0U || h == 0U) {
        return;
    }
    LCD_Fill(0, 0, (uint16_t)(w - 1U), (uint16_t)(LCD_VIEW_BAR_H - 1U),
             LCD_COLOR_BLUE);
    LCD_ShowString(16, 22, title, LCD_COLOR_WHITE, LCD_COLOR_BLUE, 2);

    LCD_Fill(0, (uint16_t)(h - LCD_VIEW_FOOT_H), (uint16_t)(w - 1U),
             (uint16_t)(h - 1U), LCD_COLOR_BLUE);
    LCD_ShowString(16, (uint16_t)(h - LCD_VIEW_FOOT_H + 24U), hint,
                   LCD_COLOR_WHITE, LCD_COLOR_BLUE, 1);
}

static int hit_view_back(uint16_t y)
{
    uint16_t h = LCD_GetHeight();

    if (h == 0U) {
        return 0;
    }
    return (y < LCD_VIEW_BAR_H) || (y >= (uint16_t)(h - LCD_VIEW_FOOT_H));
}


void lcd_album_info(void)
{
    lcd_album_hdr_t hdr;
    PartitionHeader ph;
    uint32_t base;
    uint32_t data_size;
    uint32_t part = spi_flash_table[PART_MEDIA].start_addr;
    uint16_t sample[4];
    int i;

    base = album_base(&data_size);
    memset(&ph, 0, sizeof(ph));
    memset(&hdr, 0, sizeof(hdr));
    if (spi_part_hdr_load(PART_MEDIA, &ph) != 0) {
        ph.magic = 0;
    }
    hal_spi_flash_read(base, (uint8_t *)&hdr, sizeof(hdr));

    os_printf(KERN_REPORT "album info: part=0x%08lX data=0x%08lX size=%lu\r\n",
              (unsigned long)part, (unsigned long)base, (unsigned long)data_size);
    os_printf(KERN_REPORT "  hdr magic=0x%08lX used=%lu seq=%lu crc=0x%08lX %s\r\n",
              (unsigned long)ph.magic, (unsigned long)ph.used_size,
              (unsigned long)ph.seq, (unsigned long)ph.crc,
              (ph.magic == PARTITION_MAGIC) ? "OK" : "BAD");
    os_printf(KERN_REPORT "  album magic=0x%08lX count=%u %s\r\n",
              (unsigned long)hdr.magic, (unsigned)hdr.count,
              (hdr.magic == LCD_ALBUM_MAGIC) ? "ALBM" : "NOT-ALBM");

    if (hdr.magic != LCD_ALBUM_MAGIC || hdr.count == 0U || hdr.count > LCD_ALBUM_MAX) {
        os_printf(KERN_WARN "  verdict: SPI 里没有完整相册头 -> 先跑 album 传 album.bin\r\n");
        return;
    }

    for (i = 0; i < (int)hdr.count; i++) {
        lcd_album_pic_t *p = &hdr.pic[i];
        int geo_ok = (p->w != 0U && p->h != 0U && p->w <= 800U && p->h <= 800U &&
                      p->len == (uint32_t)p->w * p->h * 2U &&
                      p->off >= sizeof(hdr) && p->off + p->len <= data_size);

        os_printf(KERN_REPORT "  [%d] %ux%u off=%lu len=%lu %s\r\n",
                  i, (unsigned)p->w, (unsigned)p->h,
                  (unsigned long)p->off, (unsigned long)p->len,
                  geo_ok ? "ok" : "BAD-GEO");
        if (geo_ok) {
            memset(sample, 0, sizeof(sample));
            hal_spi_flash_read(base + p->off, (uint8_t *)sample, sizeof(sample));
            os_printf(KERN_REPORT "       pix0=%04X %04X %04X %04X%s\r\n",
                      (unsigned)sample[0], (unsigned)sample[1],
                      (unsigned)sample[2], (unsigned)sample[3],
                      ((sample[0] == 0xFFFFU && sample[1] == 0xFFFFU) ||
                       (sample[0] == 0U && sample[1] == 0U))
                          ? " (looks empty/erased)" : "");
        }
    }
    os_printf(KERN_REPORT "  next: album test 查 LCD 写路径；lcd ui 点 ALBUM 看图\r\n");
}

void lcd_album_blit_test(void)
{
    uint16_t sw = LCD_GetWidth();
    uint16_t sh = LCD_GetHeight();
    uint16_t w = 211;
    uint16_t h = 317;
    uint16_t ox;
    uint16_t oy;
    uint16_t row;
    uint16_t i;

    if (sw < w || sh < (uint16_t)(h + LCD_UI_BAR_H)) {
        os_printf(KERN_WARN "album test: panel %ux%u too small\r\n",
                  (unsigned)sw, (unsigned)sh);
        return;
    }

    ox = (uint16_t)((sw - w) / 2U);
    oy = (uint16_t)((sh - h) / 2U);
    LCD_Clear(LCD_COLOR_BLACK);
    LCD_ShowString(8, 8, "BLIT TEST", LCD_COLOR_YELLOW, LCD_COLOR_BLACK, 2);

    /* 与相册同一条路径：一次 SetWindow + 按行 WritePixels，像素来自 RAM 非 SPI */
    LCD_SetWindow(ox, oy, (uint16_t)(ox + w - 1U), (uint16_t)(oy + h - 1U));
    /* 横向红渐变 + 纵向绿渐变 + 白色对角线：窗口宽度或换行不对时，斜线会断开或变成多条 */
    for (row = 0; row < h; row++) {
        for (i = 0; i < w; i++) {
            uint16_t r = (uint16_t)((i * 31U) / (w - 1U));
            uint16_t g = (uint16_t)((row * 63U) / (h - 1U));

            s_row[i] = (uint16_t)((r << 11) | (g << 5));
            if (i == (uint16_t)((row * (w - 1U)) / (h - 1U))) {
                s_row[i] = LCD_COLOR_WHITE;
            }
        }
        LCD_WritePixels(s_row, w);
    }

    LCD_ShowString(8, (uint16_t)(sh - 24U), "gradient + 1 diagonal?", LCD_COLOR_WHITE,
                   LCD_COLOR_BLACK, 1);
    os_printf(KERN_REPORT "album test: wrote %ux%u gradient at (%u,%u) via WritePixels\r\n",
              (unsigned)w, (unsigned)h, (unsigned)ox, (unsigned)oy);
    os_printf(KERN_REPORT "  正常: 居中方块, 左黑右红, 上暗下绿, 一条左上到右下的白斜线\r\n");
    os_printf(KERN_REPORT "  多条斜线/错位条纹 -> 窗口换行不对; 全黑 -> 像素没写进去\r\n");
}

static void show_album(int start_idx)
{
    lcd_album_hdr_t hdr;
    uint32_t base;
    uint32_t data_size;
    uint16_t x;
    uint16_t y;
    uint16_t sw = LCD_GetWidth();
    uint16_t sh = LCD_GetHeight();
    uint16_t sample[4];
    int idx;

    base = album_base(&data_size);
    memset(&hdr, 0, sizeof(hdr));
    hal_spi_flash_read(base, (uint8_t *)&hdr, sizeof(hdr));
    os_printf(KERN_REPORT "album show: base=0x%08lX magic=0x%08lX count=%u\r\n",
              (unsigned long)base, (unsigned long)hdr.magic, (unsigned)hdr.count);

    if (hdr.magic != LCD_ALBUM_MAGIC || hdr.count == 0U || hdr.count > LCD_ALBUM_MAX) {
        LCD_Clear(LCD_COLOR_YELLOW);
        LCD_ShowString(8, 40, "NO PIC", LCD_COLOR_BLACK, LCD_COLOR_YELLOW, 3);
        LCD_ShowString(8, 100, "send album.bin", LCD_COLOR_BLACK, LCD_COLOR_YELLOW, 1);
        os_printf(KERN_WARN "album: SPI 无 ALBM 头 -> 数据未写入或传输出错\r\n");
        (void)wait_touch(&x, &y, 30);
        return;
    }

    idx = start_idx;
    if (idx < 0) {
        idx = 0;
    }
    if (idx >= (int)hdr.count) {
        idx = (int)hdr.count - 1;
    }
    os_printf(KERN_REPORT "album: viewer start at %d/%u\r\n",
              idx + 1, (unsigned)hdr.count);

    while (idx >= 0 && idx < (int)hdr.count) {
        lcd_album_pic_t *p = &hdr.pic[idx];
        uint16_t ox;
        uint16_t oy;
        uint16_t dw;
        uint16_t dh;
        uint16_t avail_h;
        uint16_t scale;
        char cap[16];

        if (p->w == 0U || p->h == 0U || p->w > 800U || p->h > 800U ||
            p->len != (uint32_t)p->w * p->h * 2U ||
            p->off < sizeof(hdr) || p->off + p->len > data_size) {
            os_printf(KERN_WARN "album: pic %d bad geometry w=%u h=%u off=%lu len=%lu\r\n",
                      idx, (unsigned)p->w, (unsigned)p->h,
                      (unsigned long)p->off, (unsigned long)p->len);
            LCD_Clear(LCD_COLOR_MAGENTA);
            LCD_ShowString(8, 40, "BAD GEO", LCD_COLOR_WHITE, LCD_COLOR_MAGENTA, 3);
            (void)wait_touch(&x, &y, 30);
            break;
        }

        memset(sample, 0, sizeof(sample));
        hal_spi_flash_read(base + p->off, (uint8_t *)sample, sizeof(sample));
        os_printf(KERN_REPORT "album: show %d/%u %ux%u pix=%04X %04X %04X %04X\r\n",
                  idx + 1, (unsigned)hdr.count,
                  (unsigned)p->w, (unsigned)p->h,
                  (unsigned)sample[0], (unsigned)sample[1],
                  (unsigned)sample[2], (unsigned)sample[3]);

        if ((sample[0] & sample[1] & sample[2] & sample[3]) == 0xFFFFU) {
            os_printf(KERN_WARN "album: pic %d 全白 0xFFFF —— SPI 这块没写进去，"
                      "传输可能没跑完\r\n", idx);
        }

        LCD_Clear(LCD_COLOR_BLACK);
        draw_view_bar("BACK", "tap here or the top bar to return");

        /*
         * 显示尺寸：先按整数倍放大，再保证不超出屏幕。
         * 以前只处理放大，533x800 的图按 533 宽画进 480 宽的面板，
         * 多出的列绕回下一行，整幅图被斜切。
         */
        avail_h = (uint16_t)(sh - LCD_VIEW_BAR_H - LCD_VIEW_FOOT_H);
        dw = p->w;
        dh = p->h;
        scale = (uint16_t)(sw / p->w);
        {
            uint16_t k = (uint16_t)(avail_h / p->h);

            if (k < scale) {
                scale = k;
            }
        }
        if (scale > 1U) {
            dw = (uint16_t)(p->w * scale);
            dh = (uint16_t)(p->h * scale);
        }
        if (dw > sw) {
            dh = (uint16_t)((uint32_t)dh * sw / dw);
            dw = sw;
        }
        if (dh > avail_h) {
            dw = (uint16_t)((uint32_t)dw * avail_h / dh);
            dh = avail_h;
        }
        if (dw == 0U) {
            dw = 1U;
        }
        if (dh == 0U) {
            dh = 1U;
        }
        ox = (uint16_t)((sw - dw) / 2U);
        oy = (uint16_t)(LCD_VIEW_BAR_H + (avail_h - dh) / 2U);
        os_printf(KERN_REPORT "album: %ux%u -> %ux%u at (%u,%u)\r\n",
                  (unsigned)p->w, (unsigned)p->h,
                  (unsigned)dw, (unsigned)dh, (unsigned)ox, (unsigned)oy);

        /*
         * 按"带"显示：整帧放不进 PSRAM 堆（712x800 要 1.14MB，堆只有 960KB），
         * 所以一次只把若干源行读进 PSRAM，再把这一带连续写进 LCD。
         * 带 96KB，正常图约几十行；申请失败就退到单行，不占 PSRAM。
         * SPI DMA 只能写内部 SRAM：先读到 s_src，再 memcpy 进 PSRAM。
         */
        {
            uint32_t row_bytes = (uint32_t)p->w * 2U;
            uint16_t band_rows = (uint16_t)((96U * 1024U) / row_bytes);
            uint16_t *band;
            uint16_t loaded = 0U;
            uint16_t loaded_cnt = 0U;
            uint16_t y;

            if (band_rows == 0U) {
                band_rows = 1U;
            }
            if (band_rows > p->h) {
                band_rows = p->h;
            }
            band = (uint16_t *)os_mem_alloc((uint32_t)band_rows * row_bytes);
            if (band == NULL) {
                band_rows = 1U;
                os_printf(KERN_REPORT "album: no PSRAM (%lu free), row by row\r\n",
                          (unsigned long)os_heap_free());
            } else {
                os_printf(KERN_REPORT "album: band %u rows, %lu bytes in PSRAM\r\n",
                          (unsigned)band_rows,
                          (unsigned long)((uint32_t)band_rows * row_bytes));
            }

            LCD_SetWindow(ox, oy,
                          (uint16_t)(ox + dw - 1U), (uint16_t)(oy + dh - 1U));

            for (y = 0U; y < dh; y++) {
                /* 目标行 -> 源行，最近邻；放大和缩小用同一套映射 */
                uint16_t sy = (uint16_t)((uint32_t)y * p->h / dh);
                const uint16_t *src;
                uint32_t pos = 0U;
                uint32_t step = ((uint32_t)p->w << 16) / dw;
                uint16_t xx;

                if (band == NULL) {
                    hal_spi_flash_read(base + p->off + (uint32_t)sy * row_bytes,
                                       (uint8_t *)s_src, row_bytes);
                } else {
                    if (loaded_cnt == 0U || sy < loaded ||
                        sy >= (uint16_t)(loaded + loaded_cnt)) {
                        uint16_t n = band_rows;

                        if ((uint32_t)sy + n > p->h) {
                            n = (uint16_t)(p->h - sy);
                        }
                        for (xx = 0U; xx < n; xx++) {
                            hal_board_feed_watchdog();
                            hal_spi_flash_read(base + p->off +
                                               (uint32_t)(sy + xx) * row_bytes,
                                               (uint8_t *)s_src, row_bytes);
                            memcpy(band + (uint32_t)xx * p->w, s_src, row_bytes);
                        }
                        loaded = sy;
                        loaded_cnt = n;
                    }
                    /* PSRAM 与 LCD 共用 FSMC：先搬回内部 SRAM 再逐点写屏 */
                    memcpy(s_src, band + (uint32_t)(sy - loaded) * p->w, row_bytes);
                }
                src = s_src;

                for (xx = 0U; xx < dw; xx++) {
                    s_row[xx] = src[pos >> 16];
                    pos += step;
                }
                LCD_WritePixels(s_row, dw);
                if ((y & 0x1FU) == 0U) {
                    hal_board_feed_watchdog();
                }
            }
            if (band != NULL) {
                os_mem_free(band);
            }
        }
        /* 顶栏/底栏在画图前已经画好，图片不会覆盖它们；这里只补页码 */
        {
            int n = idx + 1;
            int c = (int)hdr.count;
            char *s = cap;

            if (n >= 10) {
                *s++ = '1';
                n -= 10;
            }
            *s++ = (char)('0' + n);
            *s++ = '/';
            if (c >= 10) {
                *s++ = '1';
                c -= 10;
            }
            *s++ = (char)('0' + c);
            *s = '\0';
        }
        LCD_ShowString((uint16_t)(sw - 96U),
                       (uint16_t)(sh - LCD_VIEW_FOOT_H + 24U),
                       cap, LCD_COLOR_WHITE, LCD_COLOR_BLUE, 1);

        if (!wait_touch(&x, &y, 60)) {
            break;
        }
        if (hit_view_back(y)) {
            os_printf(KERN_REPORT "album: back bar tapped (y=%u), return to menu\r\n",
                      (unsigned)y);
            break;
        }
        if (x < sw / 3U) {
            if (idx > 0) {
                idx--;
            } else {
                continue;       /* 已经是第一张，不重画 */
            }
        } else if (x > (sw * 2U) / 3U) {
            if (idx + 1 < (int)hdr.count) {
                idx++;
            } else {
                continue;       /* 已经是最后一张 */
            }
        } else {
            continue;           /* 中间区域不翻页 */
        }
    }
}


/* 旧菜单/粒子动画已由 LVGL 界面取代，见 lv_ui.c */

/* LVGL 界面进入相册时调用：从指定的那张开始显示，触控左右翻页，
 * 点顶部/底部蓝条返回。start_idx 越界会被夹到有效范围。 */
void lcd_album_viewer(int start_idx)
{
    show_album(start_idx);
}
