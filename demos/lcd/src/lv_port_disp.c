/**
 * lv_port_disp.c — LVGL 显示端口：把 LVGL 的渲染结果写进 FSMC 并口屏
 *
 * LVGL 用 PARTIAL 模式：缓冲区只覆盖若干行，每次 flush 给出一个矩形区域。
 * 这里把矩形设成 GRAM 窗口，再连续写像素，和相册显示走同一条路径。
 */

#include "lvgl.h"
#include "bsp_lcd.h"

#include "os_debug.h"

/* 480x40 像素 RGB565 = 38400B，放内部 SRAM。两块会到 76KB，这里只用一块。 */
#define LV_DISP_BUF_LINES   40

static lv_display_t *s_disp;
static uint32_t      s_flush_count;
static uint8_t s_buf[480 * LV_DISP_BUF_LINES * 2] __attribute__((aligned(4)));

static void disp_flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map)
{
    uint32_t w = (uint32_t)(area->x2 - area->x1 + 1);
    uint32_t h = (uint32_t)(area->y2 - area->y1 + 1);

    if (LCD_GetWidth() == 0U) {
        lv_display_flush_ready(disp);
        return;
    }

    LCD_SetWindow((uint16_t)area->x1, (uint16_t)area->y1,
                  (uint16_t)area->x2, (uint16_t)area->y2);
    LCD_WritePixels((const uint16_t *)px_map, w * h);

    if (s_flush_count == 0U) {
        os_printf("lvgl: first flush %lux%lu at (%d,%d)\r\n",
                  (unsigned long)w, (unsigned long)h,
                  (int)area->x1, (int)area->y1);
    }
    s_flush_count++;

    lv_display_flush_ready(disp);
}

lv_display_t *lv_port_disp_init(void)
{
    uint16_t w = LCD_GetWidth();
    uint16_t h = LCD_GetHeight();

    if (w == 0U) {
        w = 480;
    }
    if (h == 0U) {
        h = 800;
    }

    s_disp = lv_display_create(w, h);
    if (s_disp == NULL) {
        return NULL;
    }

    lv_display_set_flush_cb(s_disp, disp_flush_cb);
    lv_display_set_buffers(s_disp, s_buf, NULL, sizeof(s_buf),
                          LV_DISPLAY_RENDER_MODE_PARTIAL);
    return s_disp;
}
