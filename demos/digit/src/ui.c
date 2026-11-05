/**
 * 触摸写字，收成网络能吃的 14x14，再把十个分数画出来。
 *
 * 屏幕上是黑字白纸，方便看。网络要的是反过来的：笔画是 1，空白是 0。
 * 写完还要把字挪到格子中间并缩放到差不多大，否则同一个「8」
 * 写在角落和写在中间会被当成两张完全不同的图。
 */

#include "nn.h"

#include "bsp_lcd.h"
#include "hal_board.h"
#include "os_mutex.h"

#include "FreeRTOS.h"
#include "task.h"

#include <stdio.h>
#include <string.h>

#define GRID      56
#define HOLD_MS   160
#define INK_TH    20

enum {
    BTN_NONE = 0,
    BTN_CLEAR,
    BTN_GUESS,
};

static uint8_t s_ink[GRID * GRID];

static uint16_t s_canvas_x;
static uint16_t s_canvas_y;
static uint16_t s_canvas_s;
static uint16_t s_btn_y;
static uint16_t s_btn_h;
static uint16_t s_btn_w;
static uint16_t s_clear_x;
static uint16_t s_guess_x;
static uint16_t s_info_y;
static uint16_t s_bar_y;
static uint16_t s_bar_h;
static uint16_t s_bar_x;
static uint16_t s_bar_w;

static uint8_t  s_down;
static uint8_t  s_was;
static uint8_t  s_drawing;
static uint16_t s_x;
static uint16_t s_y;
static uint16_t s_lx;
static uint16_t s_ly;
static TickType_t s_seen;
static int s_btn;

static int in_rect(uint16_t x, uint16_t y,
                   uint16_t rx, uint16_t ry, uint16_t rw, uint16_t rh)
{
    return x >= rx && y >= ry && x < (uint16_t)(rx + rw) && y < (uint16_t)(ry + rh);
}

static void layout_build(void)
{
    uint16_t sw = LCD_GetWidth();
    uint16_t sh = LCD_GetHeight();
    uint16_t margin = 8;
    uint16_t top = 8;
    uint16_t info_h = 36;
    uint16_t bars = 88;
    uint16_t gap = 6;
    uint16_t avail;
    uint16_t side;

    if (sw < 64U) {
        sw = 64U;
    }
    if (sh < 160U) {
        sh = 160U;
    }

    s_btn_h = 56;
    s_btn_y = (uint16_t)(sh - s_btn_h - margin);
    s_btn_w = (uint16_t)((sw - margin * 3U) / 2U);
    s_clear_x = margin;
    s_guess_x = (uint16_t)(margin * 2U + s_btn_w);

    avail = (uint16_t)(s_btn_y - top - info_h - bars - gap * 3U);
    side = (uint16_t)(sw - margin * 2U);
    if (side > avail) {
        side = avail;
    }
    if (side < 80U) {
        side = 80U;
    }
    s_canvas_s = side;
    s_canvas_x = (uint16_t)((sw - side) / 2U);
    s_canvas_y = (uint16_t)(top + info_h + gap);
    s_info_y = top;
    s_bar_y = (uint16_t)(s_canvas_y + s_canvas_s + gap);
    s_bar_h = bars;
    s_bar_x = margin;
    s_bar_w = (uint16_t)(sw - margin * 2U);
}

static void draw_button(uint16_t x, uint16_t color, const char *text)
{
    uint16_t tw;
    uint16_t tx;

    LCD_Fill(x, s_btn_y,
             (uint16_t)(x + s_btn_w - 1U),
             (uint16_t)(s_btn_y + s_btn_h - 1U),
             color);
    tw = (uint16_t)(strlen(text) * LCD_FONT_W * 2U);
    tx = x;
    if (s_btn_w > tw) {
        tx = (uint16_t)(x + (s_btn_w - tw) / 2U);
    }
    LCD_ShowString(tx, (uint16_t)(s_btn_y + (s_btn_h - LCD_FONT_H * 2U) / 2U),
                   text, LCD_COLOR_WHITE, color, 2);
}

static void draw_chrome(void)
{
    LCD_Clear(LCD_COLOR_BLACK);
    LCD_Fill(s_canvas_x, s_canvas_y,
             (uint16_t)(s_canvas_x + s_canvas_s - 1U),
             (uint16_t)(s_canvas_y + s_canvas_s - 1U),
             LCD_COLOR_WHITE);
    draw_button(s_clear_x, LCD_COLOR_GRAY, "Clear");
    draw_button(s_guess_x, LCD_COLOR_BLUE, "Guess");
    LCD_ShowString(8, s_info_y, "Draw 0-9", LCD_COLOR_WHITE, LCD_COLOR_BLACK, 2);
}

static void cell_rect(int gx, int gy, uint16_t *x, uint16_t *y, uint16_t *w, uint16_t *h)
{
    uint16_t x0 = (uint16_t)(s_canvas_x + (uint32_t)gx * s_canvas_s / GRID);
    uint16_t y0 = (uint16_t)(s_canvas_y + (uint32_t)gy * s_canvas_s / GRID);
    uint16_t x1 = (uint16_t)(s_canvas_x + (uint32_t)(gx + 1) * s_canvas_s / GRID);
    uint16_t y1 = (uint16_t)(s_canvas_y + (uint32_t)(gy + 1) * s_canvas_s / GRID);

    if (x1 <= x0) {
        x1 = (uint16_t)(x0 + 1U);
    }
    if (y1 <= y0) {
        y1 = (uint16_t)(y0 + 1U);
    }
    *x = x0;
    *y = y0;
    *w = (uint16_t)(x1 - x0);
    *h = (uint16_t)(y1 - y0);
}

static void stamp(int gx, int gy)
{
    const int r = 3;
    int dy;
    int dx;

    for (dy = -r; dy <= r; dy++) {
        for (dx = -r; dx <= r; dx++) {
            int x = gx + dx;
            int y = gy + dy;
            uint16_t px;
            uint16_t py;
            uint16_t pw;
            uint16_t ph;

            if (dx * dx + dy * dy > r * r) {
                continue;
            }
            if (x < 0 || y < 0 || x >= GRID || y >= GRID) {
                continue;
            }
            s_ink[y * GRID + x] = 255;
            cell_rect(x, y, &px, &py, &pw, &ph);
            LCD_Fill(px, py,
                     (uint16_t)(px + pw - 1U),
                     (uint16_t)(py + ph - 1U),
                     LCD_COLOR_BLACK);
        }
    }
}

static void paint_line(int x0, int y0, int x1, int y1)
{
    int dx = (x1 > x0) ? (x1 - x0) : (x0 - x1);
    int dy = (y1 > y0) ? (y0 - y1) : (y1 - y0);
    int sx = (x0 < x1) ? 1 : -1;
    int sy = (y0 < y1) ? 1 : -1;
    int err = dx + dy;

    for (;;) {
        stamp(x0, y0);
        if (x0 == x1 && y0 == y1) {
            break;
        }
        {
            int e2 = err * 2;

            if (e2 >= dy) {
                err += dy;
                x0 += sx;
            }
            if (e2 <= dx) {
                err += dx;
                y0 += sy;
            }
        }
    }
}

static void screen_to_cell(uint16_t x, uint16_t y, int *gx, int *gy)
{
    int cx = (int)(x - s_canvas_x) * GRID / (int)s_canvas_s;
    int cy = (int)(y - s_canvas_y) * GRID / (int)s_canvas_s;

    if (cx < 0) {
        cx = 0;
    }
    if (cy < 0) {
        cy = 0;
    }
    if (cx >= GRID) {
        cx = GRID - 1;
    }
    if (cy >= GRID) {
        cy = GRID - 1;
    }
    *gx = cx;
    *gy = cy;
}

static int ink_at(int x, int y)
{
    if (x < 0 || y < 0 || x >= GRID || y >= GRID) {
        return 0;
    }
    return s_ink[y * GRID + x];
}

/* 找出笔画的外框，缩放到 14x14 的中间。框外当空白。 */
static int make_input(float out[NN_IN])
{
    int x0 = GRID;
    int y0 = GRID;
    int x1 = -1;
    int y1 = -1;
    int x;
    int y;
    int bw;
    int bh;
    int side;
    int origin_x;
    int origin_y;

    for (y = 0; y < GRID; y++) {
        for (x = 0; x < GRID; x++) {
            if (s_ink[y * GRID + x] <= INK_TH) {
                continue;
            }
            if (x < x0) {
                x0 = x;
            }
            if (y < y0) {
                y0 = y;
            }
            if (x > x1) {
                x1 = x;
            }
            if (y > y1) {
                y1 = y;
            }
        }
    }
    if (x1 < 0) {
        return -1;
    }

    bw = x1 - x0 + 1;
    bh = y1 - y0 + 1;
    side = (bw > bh ? bw : bh) * 14 / 10;
    if (side < 4) {
        side = 4;
    }
    origin_x = (x0 + x1) / 2 - side / 2;
    origin_y = (y0 + y1) / 2 - side / 2;

    for (y = 0; y < 14; y++) {
        int sy0 = origin_y + y * side / 14;
        int sy1 = origin_y + (y + 1) * side / 14;

        if (sy1 <= sy0) {
            sy1 = sy0 + 1;
        }
        for (x = 0; x < 14; x++) {
            int sx0 = origin_x + x * side / 14;
            int sx1 = origin_x + (x + 1) * side / 14;
            int sum = 0;
            int n = 0;
            int iy;
            int ix;

            if (sx1 <= sx0) {
                sx1 = sx0 + 1;
            }
            for (iy = sy0; iy < sy1; iy++) {
                for (ix = sx0; ix < sx1; ix++) {
                    sum += ink_at(ix, iy);
                    n++;
                }
            }
            out[y * 14 + x] = (n > 0) ? ((float)sum / (float)n / 255.0f) : 0.0f;
        }
    }
    return 0;
}

static void draw_thumb(const float in[NN_IN])
{
    uint16_t ox = (uint16_t)(s_bar_x + s_bar_w - 14U * 2U);
    int y;
    int x;

    for (y = 0; y < 14; y++) {
        for (x = 0; x < 14; x++) {
            uint8_t g = (uint8_t)(in[y * 14 + x] * 31.0f);
            uint16_t color = (uint16_t)((g << 11) | (g << 6) | g);
            uint16_t px = (uint16_t)(ox + (uint16_t)x * 2U);
            uint16_t py = (uint16_t)(s_info_y + (uint16_t)y * 2U);

            LCD_Fill(px, py, (uint16_t)(px + 1U), (uint16_t)(py + 1U), color);
        }
    }
}

static void draw_bars(const int percent[NN_OUT], int best)
{
    uint16_t slot = (uint16_t)(s_bar_w / NN_OUT);
    uint16_t label_h = LCD_FONT_H;
    uint16_t fill_max;
    int k;

    if (s_bar_h <= label_h + 4U) {
        return;
    }
    fill_max = (uint16_t)(s_bar_h - label_h - 4U);
    LCD_Fill(s_bar_x, s_bar_y,
             (uint16_t)(s_bar_x + s_bar_w - 1U),
             (uint16_t)(s_bar_y + s_bar_h - 1U),
             LCD_COLOR_BLACK);

    for (k = 0; k < NN_OUT; k++) {
        uint16_t bx = (uint16_t)(s_bar_x + (uint16_t)k * slot + 2U);
        uint16_t bw = (slot > 6U) ? (uint16_t)(slot - 4U) : slot;
        uint16_t bh = (uint16_t)((uint32_t)percent[k] * fill_max / 100U);
        uint16_t by;
        uint16_t color = (k == best) ? LCD_COLOR_YELLOW : LCD_COLOR_BLUE;
        char name[2];

        if (bh == 0U && percent[k] > 0) {
            bh = 1U;
        }
        by = (uint16_t)(s_bar_y + fill_max - bh);
        if (bh > 0U) {
            LCD_Fill(bx, by, (uint16_t)(bx + bw - 1U),
                     (uint16_t)(s_bar_y + fill_max - 1U), color);
        }
        name[0] = (char)('0' + k);
        name[1] = '\0';
        LCD_ShowString(bx, (uint16_t)(s_bar_y + fill_max + 2U),
                       name, LCD_COLOR_WHITE, LCD_COLOR_BLACK, 1);
    }
}

static void do_clear(void)
{
    memset(s_ink, 0, sizeof(s_ink));
    draw_chrome();
}

static void do_guess(void)
{
    float in[NN_IN];
    int percent[NN_OUT];
    int digit;
    char line[24];
    int k;

    if (make_input(in) != 0) {
        LCD_ShowString(8, s_info_y, "Draw 0-9", LCD_COLOR_WHITE, LCD_COLOR_BLACK, 2);
        printf("digit: empty\r\n");
        return;
    }

    digit = nn_predict(in, percent);
    snprintf(line, sizeof(line), "%d  %d%%", digit, percent[digit]);
    LCD_Fill(0, s_info_y, (uint16_t)(LCD_GetWidth() - 1U),
             (uint16_t)(s_info_y + LCD_FONT_H * 2U - 1U), LCD_COLOR_BLACK);
    LCD_ShowString(8, s_info_y, line, LCD_COLOR_YELLOW, LCD_COLOR_BLACK, 2);
    draw_thumb(in);
    draw_bars(percent, digit);

    printf("digit: %d  %d%%\r\n", digit, percent[digit]);
    for (k = 0; k < NN_OUT; k++) {
        printf("  %d: %d\r\n", k, percent[k]);
    }
}

static int hit_button(uint16_t x, uint16_t y)
{
    if (in_rect(x, y, s_clear_x, s_btn_y, s_btn_w, s_btn_h)) {
        return BTN_CLEAR;
    }
    if (in_rect(x, y, s_guess_x, s_btn_y, s_btn_w, s_btn_h)) {
        return BTN_GUESS;
    }
    return BTN_NONE;
}

/* GT911 手指不动时不一定上报新坐标。短时间没有新点仍当作按着。 */
static int pen_down(uint16_t *x, uint16_t *y)
{
    uint16_t tx;
    uint16_t ty;

    if (LCD_TouchRead(&tx, &ty)) {
        s_x = tx;
        s_y = ty;
        s_seen = xTaskGetTickCount();
        s_down = 1U;
    } else if (s_down) {
        if ((xTaskGetTickCount() - s_seen) > pdMS_TO_TICKS(HOLD_MS)) {
            s_down = 0U;
        }
    }
    *x = s_x;
    *y = s_y;
    return s_down ? 1 : 0;
}

void digit_ui_run(void)
{
    layout_build();
    do_clear();
    printf("digit: draw on the white pad, then Guess\r\n");
    if (!LCD_TouchOK()) {
        LCD_ShowString(8, s_info_y, "No touch", LCD_COLOR_RED, LCD_COLOR_BLACK, 2);
        printf("digit: touch controller missing\r\n");
    }

    for (;;) {
        uint16_t x = 0;
        uint16_t y = 0;
        int down;

        hal_board_feed_watchdog();
        down = pen_down(&x, &y);
        if (down) {
            s_btn = hit_button(x, y);
            if (in_rect(x, y, s_canvas_x, s_canvas_y, s_canvas_s, s_canvas_s)) {
                int gx;
                int gy;

                screen_to_cell(x, y, &gx, &gy);
                if (s_drawing) {
                    paint_line(s_lx, s_ly, gx, gy);
                } else {
                    stamp(gx, gy);
                    s_drawing = 1U;
                }
                s_lx = (uint16_t)gx;
                s_ly = (uint16_t)gy;
            } else {
                s_drawing = 0U;
            }
        } else if (s_was) {
            if (s_btn == BTN_CLEAR) {
                do_clear();
            } else if (s_btn == BTN_GUESS) {
                do_guess();
            }
            s_drawing = 0U;
            s_btn = BTN_NONE;
        }
        s_was = (uint8_t)down;
        os_sleep_ms(15);
    }
}
