/**
 * lv_ui.c — 表盘 / 天气 / 相册界面（LVGL 9.6）
 *
 * 五个独立 screen：home / weather / city / album / about，用 lv_screen_load() 切换。
 * 首页布局（480x800 竖屏，坐标都是绝对像素）：
 *
 *   ┌──────────────────────────────────┐ y=0
 *   │          ● WIFI SYNC             │ y=12   状态胶囊 128x28
 *   │  ╭────────────────────────────╮  │
 *   │  │   HH : MM    SS            │  │ y=46   时钟卡 440x160
 *   │  │   (时分 58x90 / 秒 36x58)  │  │
 *   │  │  ────────────────────────  │  │ 卡内 y=116  分隔线
 *   │  │  2026-11-21      Saturday  │  │ 卡内 y=125  日期 + 星期
 *   │  ╰────────────────────────────╯  │
 *   │  ╭────────────────────────────╮  │
 *   │  │ ◯ 26°C   Light rain  [城市]│  │ y=214  天气卡 440x134
 *   │  │   RH 62% Wind 1.2 Feels 27 │  │
 *   │  ╰────────────────────────────╯  │
 *   │  ╭────────────────────────────╮  │
 *   │  │        ( GIF 舞台 )        │  │ y=360  440x294，数据在 SPI Flash
 *   │  ╰────────────────────────────╯  │
 *   │  ╭────────────────────────────╮  │
 *   │  │ [天气] [相册] [城市] [信息]│  │ y=670  dock 440x106
 *   │  ╰────────────────────────────╯  │
 *   └──────────────────────────────────┘
 *
 * 除 GIF 外没有任何图片资源：太阳/云/雨滴是圆和圆角矩形叠出来的（panel()），
 * 大号时间是 7 段数码管用矩形拼的（s_seg_map + set_digit），所以只留一档
 * 20px 字体、靠 transform_scale 缩放，Flash 省下十几 KB。
 *
 * 时间取自硬件 RTC（hal_rtc_get_time），clock_cb 每 500ms 刷一次；
 * 天气由 weather_poll_cb 每 250ms 轮询状态；GIF 由 gif_timer_cb 每 100ms 推一帧。
 */

#include "lvgl.h"
#include "gif_port.h"
#include "lcd_demo.h"
#include "weather.h"
#include "bsp_lcd.h"
#include "hal_rtc.h"
#include "os_task.h"
#include "os_mutex.h"
#include "os_debug.h"

#include <stdio.h>
#include <string.h>

/* ---------------- 配色 ---------------- */
#define C_BG_TOP    lv_color_hex(0x060A14)
#define C_BG_BOT    lv_color_hex(0x101B30)
#define C_CARD      lv_color_hex(0x142038)
#define C_CARD2     lv_color_hex(0x1B2B48)
#define C_BORDER    lv_color_hex(0x2B4268)
#define C_TEXT      lv_color_hex(0xF1F5F9)
#define C_MUTED     lv_color_hex(0x7E93B4)
#define C_ACCENT    lv_color_hex(0x38BDF8)
#define C_WARM      lv_color_hex(0xFBBF24)
#define C_OK        lv_color_hex(0x34D399)
#define C_DANGER    lv_color_hex(0xF87171)
#define C_VISOR     lv_color_hex(0x0B1A2E)
#define C_SUIT      lv_color_hex(0xE8EEF7)

/* ---------------- 屏幕 ---------------- */
static lv_obj_t *s_scr_home;
static lv_obj_t *s_scr_weather;
static lv_obj_t *s_scr_album;
static lv_obj_t *s_scr_city;
static lv_obj_t *s_scr_about;

/* 首页会随数据变化的控件 */
static lv_obj_t *s_date_lbl;
static lv_obj_t *s_wday_lbl;
static lv_obj_t *s_dig_seg[6][7];
static lv_obj_t *s_colon_dot[4];
static lv_obj_t *s_home_city;
static lv_obj_t *s_home_temp;
static lv_obj_t *s_home_cond;
static lv_obj_t *s_home_m[3];
static lv_obj_t *s_wifi_dot;
static lv_obj_t *s_wx_sun;
static lv_obj_t *s_wx_ray[4];
static lv_obj_t *s_wx_cloud[3];
static lv_obj_t *s_wx_drop[3];

/* 天气页 */
static lv_obj_t *s_w_city;
static lv_obj_t *s_w_temp;
static lv_obj_t *s_w_cond;
static lv_obj_t *s_w_val[4];
static lv_obj_t *s_w_status;

/* 加载遮罩 */
static lv_obj_t *s_overlay;
static lv_obj_t *s_overlay_text;
static uint8_t   s_dots;
static uint32_t  s_waited;
static uint8_t   s_last_state;

/* ---------------- 前向声明 ---------------- */
static void goto_home(lv_event_t *e);
static void goto_weather(lv_event_t *e);
static void goto_album(lv_event_t *e);
static void goto_city(lv_event_t *e);
static void goto_about(lv_event_t *e);
static void dock_clicked(lv_event_t *e);
static void open_gallery(lv_event_t *e);
static void city_picked(lv_event_t *e);
static void show_overlay(const char *text);
static void hide_overlay(void);

/* ---------------- 小工具 ---------------- */

static void scr_style(lv_obj_t *scr)
{
    lv_obj_set_scrollable(scr, false);
    lv_obj_set_style_bg_color(scr, C_BG_TOP, 0);
    lv_obj_set_style_bg_grad_color(scr, C_BG_BOT, 0);
    lv_obj_set_style_bg_grad_dir(scr, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_border_width(scr, 0, 0);
    lv_obj_set_style_pad_all(scr, 0, 0);
}

/* scale: 100 = 20px 原尺寸 */
static lv_obj_t *txt(lv_obj_t *parent, const char *s, lv_color_t color,
                     int x, int y, int scale)
{
    lv_obj_t *l = lv_label_create(parent);

    lv_label_set_text(l, s);
    lv_obj_set_style_text_font(l, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(l, color, 0);
    lv_obj_set_pos(l, x, y);
    if (scale != 100) {
        lv_obj_set_style_transform_scale_x(l, (scale * 256) / 100, 0);
        lv_obj_set_style_transform_scale_y(l, (scale * 256) / 100, 0);
    }
    return l;
}

static lv_obj_t *panel(lv_obj_t *parent, int x, int y, int w, int h,
                       lv_color_t color, int radius)
{
    lv_obj_t *o = lv_obj_create(parent);

    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    lv_obj_set_scrollable(o, false);
    lv_obj_set_clickable(o, false);
    lv_obj_set_style_bg_color(o, color, 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(o, radius, 0);
    lv_obj_set_style_border_width(o, 0, 0);
    lv_obj_set_style_pad_all(o, 0, 0);
    return o;
}

/* 带 1px 细高光描边的现代卡片（替代原来的粗顶栏方框） */
static lv_obj_t *glass_card(lv_obj_t *parent, int x, int y, int w, int h,
                            lv_color_t bg, int radius)
{
    lv_obj_t *o = panel(parent, x, y, w, h, bg, radius);

    lv_obj_set_style_border_width(o, 1, 0);
    lv_obj_set_style_border_color(o, C_BORDER, 0);
    lv_obj_set_style_border_opa(o, LV_OPA_70, 0);
    return o;
}

/* ---------------- 时间区：无框悬浮，时分大(白) + 秒钟小(青) ----------------
 *
 * 去掉原来的深蓝外框和 6px 粗青条，直接悬浮在星空背景上：
 *   - 前 4 位（HH:MM）56x96 纯白高亮，作为视觉中心
 *   - 后 2 位（SS）32x54 天青色下沉对齐，拉开主次层次
 *   - 日期与星期收纳进下方的细描边胶囊条
 */
/* bit0=A … bit6=G，bit7=中间横杠 '-' */
static const uint8_t s_seg_map[10] = {
    0x3FU, 0x06U, 0x5BU, 0x4FU, 0x66U,
    0x6DU, 0x7DU, 0x07U, 0x7FU, 0x6FU
};

static lv_obj_t *seg_bar(lv_obj_t *parent, int x, int y, int w, int h,
                         lv_color_t color)
{
    return panel(parent, x, y, w, h, color, 4);
}

/* 每一段之间留出 g 像素缝隙，避免横竖段粘连成一团方框看不清数字 */
static void make_digit(lv_obj_t *parent, int idx, int x, int y,
                       int w, int h, int t, lv_color_t color)
{
    const int mid = h / 2;
    const int g = 3;
    const int vh = mid - t - g;

    /* A(上横) B(右上竖) C(右下竖) D(下横) E(左下竖) F(左上竖) G(中横) */
    s_dig_seg[idx][0] = seg_bar(parent, x + t + g, y,             w - 2 * (t + g), t,  color);
    s_dig_seg[idx][1] = seg_bar(parent, x + w - t, y + t + g / 2, t,               vh, color);
    s_dig_seg[idx][2] = seg_bar(parent, x + w - t, y + mid + g,   t,               vh, color);
    s_dig_seg[idx][3] = seg_bar(parent, x + t + g, y + h - t,     w - 2 * (t + g), t,  color);
    s_dig_seg[idx][4] = seg_bar(parent, x,         y + mid + g,   t,               vh, color);
    s_dig_seg[idx][5] = seg_bar(parent, x,         y + t + g / 2, t,               vh, color);
    s_dig_seg[idx][6] = seg_bar(parent, x + t + g, y + mid - t / 2, w - 2 * (t + g), t, color);
}

/* v: 0..9 显示数字；-1 显示中间一道亮横杠 '-'（绝不整颗熄灭让人以为没显示） */
static void set_digit(int idx, int v)
{
    uint8_t mask = (v >= 0 && v <= 9) ? s_seg_map[v] : 0x40U;
    int i;

    for (i = 0; i < 7; i++) {
        if (s_dig_seg[idx][i] != NULL) {
            /* 熄灭段完全隐藏或极淡(8%)，只突出亮起的笔画，防止“所有段看起来像8” */
            lv_obj_set_style_bg_opa(s_dig_seg[idx][i],
                                    (mask & (1U << i)) ? LV_OPA_COVER : LV_OPA_0, 0);
        }
    }
}

static void set_colons(int on)
{
    int i;
    lv_opa_t opa = on ? LV_OPA_COVER : LV_OPA_30;

    for (i = 0; i < 2; i++) {
        if (s_colon_dot[i] != NULL) {
            lv_obj_set_style_bg_opa(s_colon_dot[i], opa, 0);
        }
    }
}

static void build_clock(lv_obj_t *parent)
{
    /* 深色高对比度底座卡片，让纯白时分、亮青秒钟和下方日期一眼看清 */
    lv_obj_t *box = glass_card(parent, 20, 46, 440, 160,
                               lv_color_hex(0x0B1324), 26);
    const int y_hm = 16;
    const int y_s  = 48;
    const int xs_hm[4] = { 24, 94, 184, 254 };
    const int xs_s[2]  = { 338, 382 };
    int i;

    for (i = 0; i < 4; i++) {
        make_digit(box, i, xs_hm[i], y_hm, 58, 90, 10, lv_color_white());
        set_digit(i, 0);
    }
    for (i = 0; i < 2; i++) {
        make_digit(box, 4 + i, xs_s[i], y_s, 36, 58, 7, C_ACCENT);
        set_digit(4 + i, 0);
    }

    s_colon_dot[0] = panel(box, 164, y_hm + 24, 10, 10, C_ACCENT, LV_RADIUS_CIRCLE);
    s_colon_dot[1] = panel(box, 164, y_hm + 56, 10, 10, C_ACCENT, LV_RADIUS_CIRCLE);
    set_colons(1);

    /* 分隔细线 */
    (void)panel(box, 24, 116, 392, 1, C_BORDER, 0);

    /* 日期 + 星期：100% 原生 20px 字体（不缩放，笔画锐利清晰） */
    s_date_lbl = txt(box, "2026-01-01", lv_color_white(), 24, 125, 100);
    s_wday_lbl = txt(box, "Syncing...", C_ACCENT, 240, 125, 100);
    lv_obj_set_width(s_wday_lbl, 176);
    lv_obj_set_style_text_align(s_wday_lbl, LV_TEXT_ALIGN_RIGHT, 0);
}

/* 天气图标：圆和条拼出来，不占图片 Flash。
 * 0=晴 1=云 2=雨 3=雪 4=雷 5=未知 */
static int wx_kind(const char *cond)
{
    char buf[24];
    size_t i;

    if (cond == NULL || cond[0] == '\0') {
        return 5;
    }
    for (i = 0; cond[i] != '\0' && i < sizeof(buf) - 1U; i++) {
        char c = cond[i];
        buf[i] = (char)((c >= 'A' && c <= 'Z') ? (c + 32) : c);
    }
    buf[i] = '\0';

    if (strstr(buf, "thunder") || strstr(buf, "storm")) {
        return 4;
    }
    if (strstr(buf, "snow") || strstr(buf, "sleet")) {
        return 3;
    }
    if (strstr(buf, "rain") || strstr(buf, "shower") || strstr(buf, "drizzle")) {
        return 2;
    }
    if (strstr(buf, "cloud") || strstr(buf, "overcast") ||
        strstr(buf, "fog") || strstr(buf, "mist")) {
        return 1;
    }
    if (strstr(buf, "sun") || strstr(buf, "clear")) {
        return 0;
    }
    return 5;
}

static void wx_show(lv_obj_t *o, int on)
{
    if (o != NULL) {
        lv_obj_set_hidden(o, on ? false : true);
    }
}

static void wx_icon_apply(int kind)
{
    int sun = (kind == 0 || kind == 5);
    int cloud = (kind == 1 || kind == 2 || kind == 3 || kind == 4);
    int drop = (kind == 2 || kind == 3 || kind == 4);
    int i;
    lv_color_t drop_c = (kind == 3) ? lv_color_white() : C_ACCENT;
    lv_color_t sun_c = (kind == 4) ? C_WARM : C_WARM;

    wx_show(s_wx_sun, sun || kind == 4);
    if (s_wx_sun != NULL) {
        lv_obj_set_style_bg_color(s_wx_sun, sun_c, 0);
    }
    for (i = 0; i < 4; i++) {
        wx_show(s_wx_ray[i], sun);
    }
    for (i = 0; i < 3; i++) {
        wx_show(s_wx_cloud[i], cloud);
        wx_show(s_wx_drop[i], drop);
        if (s_wx_drop[i] != NULL) {
            lv_obj_set_style_bg_color(s_wx_drop[i], drop_c, 0);
        }
    }
}

static void build_wx_icon(lv_obj_t *box, int x, int y)
{
    s_wx_sun = panel(box, x + 26, y + 22, 36, 36, C_WARM, LV_RADIUS_CIRCLE);
    s_wx_ray[0] = panel(box, x + 40, y + 6, 8, 12, C_WARM, 2);
    s_wx_ray[1] = panel(box, x + 40, y + 70, 8, 12, C_WARM, 2);
    s_wx_ray[2] = panel(box, x + 8, y + 38, 12, 8, C_WARM, 2);
    s_wx_ray[3] = panel(box, x + 68, y + 38, 12, 8, C_WARM, 2);

    s_wx_cloud[0] = panel(box, x + 14, y + 36, 36, 26, C_SUIT, 13);
    s_wx_cloud[1] = panel(box, x + 36, y + 28, 40, 30, C_SUIT, 15);
    s_wx_cloud[2] = panel(box, x + 28, y + 44, 46, 22, lv_color_hex(0xC5D0E0), 11);

    s_wx_drop[0] = panel(box, x + 26, y + 70, 6, 14, C_ACCENT, 3);
    s_wx_drop[1] = panel(box, x + 42, y + 74, 6, 14, C_ACCENT, 3);
    s_wx_drop[2] = panel(box, x + 58, y + 70, 6, 14, C_ACCENT, 3);
    wx_icon_apply(5);
}

static void build_weather_card(lv_obj_t *parent)
{
    lv_obj_t *box = glass_card(parent, 20, 214, 440, 134, C_CARD, 26);
    lv_obj_t *orb;
    lv_obj_t *city_pill;
    static const char *tag[3] = { "RH --", "Wind --", "Feels --" };
    int i;

    lv_obj_set_clickable(box, true);
    lv_obj_add_event_cb(box, goto_weather, LV_EVENT_CLICKED, NULL);

    /* 天气图标放在柔和圆形底托里，不再直接裸贴在卡片上 */
    orb = panel(box, 14, 18, 92, 92, C_CARD2, LV_RADIUS_CIRCLE);
    lv_obj_set_style_border_width(orb, 1, 0);
    lv_obj_set_style_border_color(orb, C_BORDER, 0);
    build_wx_icon(box, 16, 18);

    s_home_temp = txt(box, "--°", lv_color_white(), 122, 14, 175);
    s_home_cond = txt(box, "Waiting...", C_ACCENT, 124, 56, 95);

    /* 右上角城市胶囊 */
    city_pill = panel(box, 292, 16, 132, 32, C_CARD2, 16);
    s_home_city = txt(city_pill, weather_get_city(), C_TEXT, 0, 5, 85);
    lv_obj_set_width(s_home_city, 132);
    lv_obj_set_style_text_align(s_home_city, LV_TEXT_ALIGN_CENTER, 0);

    for (i = 0; i < 3; i++) {
        lv_obj_t *p = panel(box, 122 + i * 102, 92, 96, 28, C_CARD2, 14);

        s_home_m[i] = txt(p, tag[i], C_MUTED, 10, 4, 70);
    }
}

/* ---------------- 首页 ---------------- */

static void build_home(void)
{
    lv_obj_t *scr = lv_obj_create(NULL);
    lv_obj_t *dock;
    int i;

    scr_style(scr);
    s_scr_home = scr;

    /* 顶部星空微点 */
    for (i = 0; i < 10; i++) {
        lv_obj_t *st = lv_obj_create(scr);
        int x = 18 + (i * 97) % 450;
        int y = 14 + (i * 53) % 140;

        lv_obj_set_size(st, (i % 3 == 0) ? 3 : 2, (i % 3 == 0) ? 3 : 2);
        lv_obj_set_pos(st, x, y);
        lv_obj_set_scrollable(st, false);
        lv_obj_set_clickable(st, false);
        lv_obj_set_style_radius(st, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_border_width(st, 0, 0);
        lv_obj_set_style_bg_color(st, lv_color_hex(0x9FC4E8), 0);
        lv_obj_set_style_bg_opa(st, LV_OPA_30, 0);
    }

    /* 顶部状态行：精致小胶囊 */
    {
        lv_obj_t *top = glass_card(scr, 176, 12, 128, 28, C_CARD, 14);

        s_wifi_dot = panel(top, 14, 9, 10, 10, C_MUTED, LV_RADIUS_CIRCLE);
        txt(top, "WIFI SYNC", C_MUTED, 32, 4, 70);
    }

    build_clock(scr);
    build_weather_card(scr);

    /* GIF 舞台区：圆角内陷画框 + 细高光边 */
    {
        lv_obj_t *frame = glass_card(scr, 20, 360, 440, 294,
                                     lv_color_hex(0x0D1628), 28);
        const lv_image_dsc_t *dsc = gif_image();

        lv_obj_set_style_pad_all(frame, 4, 0);

        if (dsc != NULL) {
            lv_obj_t *img = lv_image_create(frame);

            lv_image_set_src(img, dsc);
            /* 帧已在 gif_port 里整数 2 倍放大，这里 1:1 贴，不再走软件变换。 */
            lv_image_set_antialias(img, false);
            lv_obj_center(img);
            gif_bind(img);
        } else {
            txt(frame, "no gif", C_MUTED, 168, 122, 110);
            txt(frame, "send with: gif", C_MUTED, 132, 162, 80);
        }
    }

    /* 底部悬浮胶囊 Dock：一体式圆角底座 + 4 个轻巧入口，替代原来的 4 个笨重大方框 */
    dock = glass_card(scr, 20, 670, 440, 106, C_CARD, 34);
    {
        static const char *icons[4] = {
            LV_SYMBOL_REFRESH, LV_SYMBOL_IMAGE, LV_SYMBOL_GPS, LV_SYMBOL_SETTINGS
        };
        static const char *names[4] = { "Weather", "Photos", "City", "Device" };

        for (i = 0; i < 4; i++) {
            lv_obj_t *b = lv_button_create(dock);
            lv_obj_t *pill;

            lv_obj_set_pos(b, 8 + i * 107, 8);
            lv_obj_set_size(b, 102, 90);
            lv_obj_set_style_radius(b, 26, 0);
            lv_obj_set_style_bg_color(b, C_CARD2, 0);
            lv_obj_set_style_bg_opa(b, LV_OPA_0, 0);
            lv_obj_set_style_bg_opa(b, LV_OPA_80, LV_STATE_PRESSED);
            lv_obj_set_style_shadow_width(b, 0, 0);
            lv_obj_set_style_border_width(b, 0, 0);
            lv_obj_set_style_pad_all(b, 0, 0);

            /* 图标圆形底托 */
            pill = panel(b, 27, 8, 48, 44, C_CARD2, 22);

            lv_obj_t *ic = lv_label_create(pill);
            lv_label_set_text(ic, icons[i]);
            lv_obj_set_style_text_font(ic, &lv_font_montserrat_20, 0);
            lv_obj_set_style_text_color(ic, C_ACCENT, 0);
            lv_obj_center(ic);

            txt(b, names[i], C_MUTED, 14, 58, 75);

            if (i > 0) {
                (void)panel(dock, 6 + i * 107, 26, 1, 54, C_BORDER, 0);
            }

            lv_obj_add_event_cb(b, dock_clicked, LV_EVENT_CLICKED,
                                (void *)(intptr_t)i);
        }
    }
}

/* ===================== 页面切换 ===================== */

static void show_overlay(const char *text);
static void hide_overlay(void);

static void goto_home(lv_event_t *e)
{
    (void)e;
    lv_screen_load(s_scr_home);
}

static void goto_weather(lv_event_t *e)
{
    (void)e;
    lv_screen_load(s_scr_weather);
    if (weather_state() == WEATHER_FETCHING) {
        show_overlay("Fetching weather");
    }
}

static void goto_album(lv_event_t *e)
{
    (void)e;
    lv_screen_load(s_scr_album);
}

static void goto_city(lv_event_t *e)
{
    (void)e;
    lv_screen_load(s_scr_city);
}

static void goto_about(lv_event_t *e)
{
    (void)e;
    lv_screen_load(s_scr_about);
}

/* 首页 4 个 dock 按钮的入口，用 user_data 区分 */
static void dock_clicked(lv_event_t *e)
{
    intptr_t v = (intptr_t)lv_event_get_user_data(e);

    switch (v) {
    case 0: goto_weather(e); break;
    case 1: goto_album(e);   break;
    case 2: goto_city(e);    break;
    default: goto_about(e);  break;
    }
}

/* 全屏相册查看器；返回后整屏重画 */
static void open_gallery(lv_event_t *e)
{
    intptr_t v = (intptr_t)lv_event_get_user_data(e);
    int idx = (v > 0) ? (int)(v - 1) : 0;

    lcd_album_viewer(idx);
    lv_indev_reset(NULL, NULL);
    lv_obj_invalidate(lv_screen_active());
}

static void city_picked(lv_event_t *e)
{
    const char *city = (const char *)lv_event_get_user_data(e);

    os_printf("ui: city -> %s\r\n", city);
    weather_fetch_async(city);
    lv_screen_load(s_scr_weather);
    show_overlay("Fetching weather");
}

/* ---------------- 遮罩 ---------------- */

static void show_overlay(const char *text)
{
    lv_obj_t *scr = lv_screen_active();

    if (s_overlay == NULL) {
        s_overlay = lv_obj_create(scr);
        lv_obj_set_size(s_overlay, 480, 800);
        lv_obj_set_pos(s_overlay, 0, 0);
        lv_obj_set_style_bg_color(s_overlay, lv_color_hex(0x05090F), 0);
        lv_obj_set_style_bg_opa(s_overlay, LV_OPA_80, 0);
        lv_obj_set_style_border_width(s_overlay, 0, 0);
        lv_obj_set_style_radius(s_overlay, 0, 0);
        lv_obj_set_scrollable(s_overlay, false);
        lv_obj_set_style_pad_all(s_overlay, 0, 0);

        s_overlay_text = lv_label_create(s_overlay);
        lv_obj_set_style_text_font(s_overlay_text, &lv_font_montserrat_20, 0);
        lv_obj_set_style_text_color(s_overlay_text, C_TEXT, 0);
        lv_obj_align(s_overlay_text, LV_ALIGN_CENTER, 0, 0);
    } else if (lv_obj_get_parent(s_overlay) != scr) {
        lv_obj_set_parent(s_overlay, scr);
    }

    lv_label_set_text(s_overlay_text, text);
    lv_obj_move_foreground(s_overlay);
    lv_obj_set_hidden(s_overlay, false);
}

static void hide_overlay(void)
{
    if (s_overlay != NULL) {
        lv_obj_set_hidden(s_overlay, true);
    }
}

/* ---------------- 刷新 ---------------- */

static void refresh_home_weather(void)
{
    const weather_info_t *w = weather_info();
    char buf[24];

    if (s_home_city != NULL) {
        lv_label_set_text(s_home_city, w->valid ? w->city : weather_get_city());
    }
    if (s_home_temp != NULL) {
        if (w->valid) {
            lv_label_set_text_fmt(s_home_temp, "%d°C", (int)w->temp);
        } else {
            lv_label_set_text(s_home_temp, "--°C");
        }
    }
    if (s_home_cond != NULL) {
        lv_label_set_text(s_home_cond, w->valid ? w->cond : "no weather");
    }
    if (s_home_m[0] != NULL) {
        if (w->valid) {
            snprintf(buf, sizeof(buf), "RH %d%%", (int)w->humidity);
            lv_label_set_text(s_home_m[0], buf);
            snprintf(buf, sizeof(buf), "Wind %d.%d",
                     w->wind_x10 / 10, w->wind_x10 % 10);
            lv_label_set_text(s_home_m[1], buf);
            snprintf(buf, sizeof(buf), "Feels %d", (int)w->feels);
            lv_label_set_text(s_home_m[2], buf);
        } else {
            lv_label_set_text(s_home_m[0], "RH --");
            lv_label_set_text(s_home_m[1], "Wind --");
            lv_label_set_text(s_home_m[2], "Feels --");
        }
    }
    wx_icon_apply(w->valid ? wx_kind(w->cond) : 5);
    if (s_wifi_dot != NULL) {
        lv_obj_set_style_bg_color(s_wifi_dot,
                                  weather_has_credentials() ? C_OK : C_MUTED, 0);
    }
}

static void refresh_weather_page(void)
{
    const weather_info_t *w = weather_info();
    char buf[48];

    if (s_w_city != NULL) {
        lv_label_set_text(s_w_city, w->valid ? w->city : weather_get_city());
    }
    if (s_w_temp != NULL) {
        if (w->valid) {
            lv_label_set_text_fmt(s_w_temp, "%d", (int)w->temp);
        } else {
            lv_label_set_text(s_w_temp, "--");
        }
    }
    if (s_w_cond != NULL) {
        lv_label_set_text(s_w_cond, w->valid ? w->cond : "no data");
    }
    if (w->valid) {
        if (s_w_val[0]) lv_label_set_text_fmt(s_w_val[0], "%d%%", (int)w->humidity);
        if (s_w_val[1]) lv_label_set_text_fmt(s_w_val[1], "%d.%d",
                                              w->wind_x10 / 10, w->wind_x10 % 10);
        if (s_w_val[2]) lv_label_set_text_fmt(s_w_val[2], "%d", (int)w->pressure);
        if (s_w_val[3]) lv_label_set_text_fmt(s_w_val[3], "%d", (int)w->uv);
    }
    if (s_w_status != NULL) {
        if (weather_state() == WEATHER_FAIL) {
            snprintf(buf, sizeof(buf), "failed: %s", weather_error());
            lv_label_set_text(s_w_status, buf);
            lv_obj_set_style_text_color(s_w_status, C_DANGER, 0);
        } else if (w->valid) {
            lv_label_set_text(s_w_status, "source: wttr.in via ESP8266");
            lv_obj_set_style_text_color(s_w_status, C_MUTED, 0);
        } else {
            lv_label_set_text(s_w_status, "no data yet");
            lv_obj_set_style_text_color(s_w_status, C_MUTED, 0);
        }
    }
}

/* 时钟：500ms 刷一次。数码管只在时分秒变化时改段，冒号负责眨眼。 */
static void clock_cb(lv_timer_t *t)
{
    static uint8_t last_h = 0xFFU;
    static uint8_t last_m = 0xFFU;
    static uint8_t last_s = 0xFFU;
    static uint8_t last_sync = 0xFFU;
    static uint8_t colon_on = 1U;
    hal_rtc_time_t rt;
    uint8_t synced;
    char buf[32];

    (void)t;

    colon_on ^= 1U;
    set_colons(colon_on);

    if (hal_rtc_get_time(&rt) != 0) {
        return;
    }

    synced = (rt.year >= 2020U) ? 1U : 0U;

    /* 即使还没联网校准(year<2020)，也照常把 RTC 正在走的时:分:秒画出来，
     * 绝不把数码管全关掉（之前设成 -1 全灭，屏幕上看起来像没显示时间）。 */
    if (rt.hour != last_h || rt.minute != last_m ||
        rt.second != last_s || synced != last_sync) {
        last_h = rt.hour;
        last_m = rt.minute;
        last_s = rt.second;
        last_sync = synced;

        set_digit(0, (int)((rt.hour / 10U) % 10U));
        set_digit(1, (int)(rt.hour % 10U));
        set_digit(2, (int)((rt.minute / 10U) % 10U));
        set_digit(3, (int)(rt.minute % 10U));
        set_digit(4, (int)((rt.second / 10U) % 10U));
        set_digit(5, (int)(rt.second % 10U));

        if (synced) {
            static const char *full[7] = {
                "Sunday", "Monday", "Tuesday", "Wednesday",
                "Thursday", "Friday", "Saturday"
            };
            snprintf(buf, sizeof(buf), "%04u-%02u-%02u", rt.year, rt.month, rt.day);
            lv_label_set_text(s_date_lbl, buf);
            lv_label_set_text(s_wday_lbl, full[(rt.wday < 7U) ? rt.wday : 0]);
        } else {
            lv_label_set_text(s_date_lbl, "RTC Running");
            lv_label_set_text(s_wday_lbl, "WiFi Sync...");
        }
    }
}

/* GIF 只在首页推进。拉天气时也要继续播：
 * 开机就会进入 FETCHING，若这时停帧，画面就只动一下然后冻住。 */
static void gif_timer_cb(lv_timer_t *t)
{
    (void)t;
    if (lv_screen_active() == s_scr_home) {
        gif_tick();
    }
}

/* 天气状态轮询：250ms */
static void weather_poll_cb(lv_timer_t *t)
{
    weather_state_t st = weather_state();
    static const char *dots = "...";
    static uint32_t seen_epoch;

    (void)t;

    if (st == WEATHER_FETCHING) {
        char buf[64];

        s_waited += 250U;
        s_dots = (uint8_t)((s_dots + 1U) % 3U);
        snprintf(buf, sizeof(buf), "Fetching weather%.*s\n%s  %lus",
                 (int)(s_dots + 1U), dots, weather_stage(),
                 (unsigned long)(s_waited / 1000U));
        if (s_overlay_text != NULL) {
            lv_label_set_text(s_overlay_text, buf);
        }
        s_last_state = (uint8_t)WEATHER_FETCHING;
        return;
    }

    s_waited = 0U;

    /* epoch 在每次发布结果时加 1。只比状态的话，上一次已经是 OK，
     * 这次又成功，两次都是 OK，遮罩不关、温度也不换。 */
    if (st != s_last_state || weather_epoch() != seen_epoch) {
        s_last_state = (uint8_t)st;
        seen_epoch = weather_epoch();
        if (st == WEATHER_OK || st == WEATHER_FAIL) {
            hide_overlay();
            refresh_home_weather();
            refresh_weather_page();
        }
    }
}

/* ===================== 天气页 ===================== */

static void build_weather(void)
{
    lv_obj_t *scr = lv_obj_create(NULL);
    lv_obj_t *c;
    static const char *names[4] = { "Humidity", "Wind", "Pressure", "UV" };
    int i;

    scr_style(scr);
    s_scr_weather = scr;

    txt(scr, "Weather", C_TEXT, 26, 24, 130);

    c = glass_card(scr, 20, 80, 440, 210, C_CARD, 26);
    s_w_city = txt(c, weather_get_city(), C_TEXT, 24, 18, 100);
    s_w_temp = txt(c, "--", C_TEXT, 24, 52, 250);
    s_w_cond = txt(c, "no data", C_ACCENT, 24, 132, 100);

    for (i = 0; i < 4; i++) {
        lv_obj_t *b = glass_card(scr, 20 + (i % 2) * 226, 312 + (i / 2) * 100,
                                 214, 88, C_CARD2, 18);
        txt(b, names[i], C_MUTED, 16, 12, 70);
        s_w_val[i] = txt(b, "--", C_TEXT, 16, 40, 100);
    }

    s_w_status = txt(scr, "no data yet", C_MUTED, 24, 526, 70);

    /* 左 City，右 Back。点错页不是字写反，是触控 X 镜像，在 GT9_MIRROR_X 里修。 */
    {
        lv_obj_t *b = lv_button_create(scr);

        lv_obj_set_pos(b, 20, 580);
        lv_obj_set_size(b, 214, 68);
        lv_obj_set_style_radius(b, 18, 0);
        lv_obj_set_style_bg_color(b, C_ACCENT, 0);
        lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
        lv_obj_set_style_shadow_width(b, 0, 0);
        lv_obj_add_event_cb(b, goto_city, LV_EVENT_CLICKED, NULL);
        lv_obj_t *l = lv_label_create(b);
        lv_label_set_text(l, "City");
        lv_obj_set_style_text_font(l, &lv_font_montserrat_20, 0);
        lv_obj_set_style_text_color(l, lv_color_hex(0x07121F), 0);
        lv_obj_center(l);
    }
    {
        lv_obj_t *b = lv_button_create(scr);

        lv_obj_set_pos(b, 246, 580);
        lv_obj_set_size(b, 214, 68);
        lv_obj_set_style_radius(b, 18, 0);
        lv_obj_set_style_bg_color(b, C_CARD, 0);
        lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
        lv_obj_set_style_shadow_width(b, 0, 0);
        lv_obj_add_event_cb(b, goto_home, LV_EVENT_CLICKED, NULL);
        lv_obj_t *l = lv_label_create(b);
        lv_label_set_text(l, "Back");
        lv_obj_set_style_text_font(l, &lv_font_montserrat_20, 0);
        lv_obj_set_style_text_color(l, C_TEXT, 0);
        lv_obj_center(l);
    }

    txt(scr, "tap City to switch, Back to watch", C_MUTED, 24, 668, 70);
}

/* ===================== 城市选择 ===================== */

static void build_city(void)
{
    lv_obj_t *scr = lv_obj_create(NULL);
    int n = weather_city_count();
    int i;

    scr_style(scr);
    s_scr_city = scr;

    txt(scr, "Choose city", C_TEXT, 26, 24, 130);

    for (i = 0; i < n && i < 6; i++) {
        lv_obj_t *b = lv_button_create(scr);

        lv_obj_set_pos(b, 20, 84 + i * 84);
        lv_obj_set_size(b, 440, 72);
        lv_obj_set_style_radius(b, 18, 0);
        lv_obj_set_style_bg_color(b, C_CARD2, 0);
        lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
        lv_obj_set_style_shadow_width(b, 0, 0);
        lv_obj_add_event_cb(b, city_picked, LV_EVENT_CLICKED,
                            (void *)weather_city_at(i));

        lv_obj_t *l = lv_label_create(b);
        lv_label_set_text(l, weather_city_at(i));
        lv_obj_set_style_text_font(l, &lv_font_montserrat_20, 0);
        lv_obj_set_style_text_color(l, C_TEXT, 0);
        lv_obj_set_pos(l, 24, 24);
    }

    {
        lv_obj_t *b = lv_button_create(scr);

        lv_obj_set_pos(b, 20, 610);
        lv_obj_set_size(b, 440, 68);
        lv_obj_set_style_radius(b, 18, 0);
        lv_obj_set_style_bg_color(b, C_CARD, 0);
        lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
        lv_obj_set_style_shadow_width(b, 0, 0);
        lv_obj_add_event_cb(b, goto_home, LV_EVENT_CLICKED, NULL);
        lv_obj_t *l = lv_label_create(b);
        lv_label_set_text(l, "Back");
        lv_obj_set_style_text_font(l, &lv_font_montserrat_20, 0);
        lv_obj_set_style_text_color(l, C_TEXT, 0);
        lv_obj_center(l);
    }

    txt(scr, "wifi <ssid> <pwd> over serial to change network",
        C_MUTED, 20, 700, 70);
}

/* ===================== 相册 ===================== */

static void build_album(void)
{
    lv_obj_t *scr = lv_obj_create(NULL);
    int n = lcd_album_count();
    int i;

    scr_style(scr);
    s_scr_album = scr;

    txt(scr, "Photos", C_TEXT, 26, 24, 130);

    if (n > 0) {
        lv_obj_t *b = lv_button_create(scr);

        lv_obj_set_pos(b, 20, 84);
        lv_obj_set_size(b, 440, 74);
        lv_obj_set_style_radius(b, 18, 0);
        lv_obj_set_style_bg_color(b, C_ACCENT, 0);
        lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
        lv_obj_set_style_shadow_width(b, 0, 0);
        lv_obj_add_event_cb(b, open_gallery, LV_EVENT_CLICKED, (void *)(intptr_t)1);

        lv_obj_t *l = lv_label_create(b);
        lv_label_set_text_fmt(l, "Slideshow  (%d photos)", n);
        lv_obj_set_style_text_font(l, &lv_font_montserrat_20, 0);
        lv_obj_set_style_text_color(l, lv_color_hex(0x07121F), 0);
        lv_obj_center(l);
    } else {
        txt(scr, "No photos in SPI flash", C_DANGER, 24, 92, 100);
        txt(scr, "send with:  album  (serial XMODEM)", C_MUTED, 24, 126, 70);
    }

    for (i = 0; i < n && i < 6; i++) {
        uint16_t w = 0;
        uint16_t h = 0;
        char buf[48];
        lv_obj_t *row;

        if (lcd_album_get(i, &w, &h) != 0) {
            continue;
        }
        row = panel(scr, 20, 176 + i * 78, 440, 68, C_CARD2, 16);
        lv_obj_set_clickable(row, true);
        lv_obj_add_event_cb(row, open_gallery, LV_EVENT_CLICKED,
                            (void *)(intptr_t)(i + 1));

        snprintf(buf, sizeof(buf), "Photo %d", i + 1);
        txt(row, buf, C_TEXT, 20, 22, 100);
        snprintf(buf, sizeof(buf), "%ux%u", (unsigned)w, (unsigned)h);
        txt(row, buf, C_MUTED, 320, 24, 70);
    }

    {
        lv_obj_t *b = lv_button_create(scr);

        lv_obj_set_pos(b, 20, 690);
        lv_obj_set_size(b, 440, 68);
        lv_obj_set_style_radius(b, 18, 0);
        lv_obj_set_style_bg_color(b, C_CARD, 0);
        lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
        lv_obj_set_style_shadow_width(b, 0, 0);
        lv_obj_add_event_cb(b, goto_home, LV_EVENT_CLICKED, NULL);
        lv_obj_t *l = lv_label_create(b);
        lv_label_set_text(l, "Back");
        lv_obj_set_style_text_font(l, &lv_font_montserrat_20, 0);
        lv_obj_set_style_text_color(l, C_TEXT, 0);
        lv_obj_center(l);
    }
}

/* ===================== 设备信息 ===================== */

static void build_about(void)
{
    lv_obj_t *scr = lv_obj_create(NULL);
    lv_obj_t *c;
    char buf[64];

    scr_style(scr);
    s_scr_about = scr;

    txt(scr, "Device info", C_TEXT, 26, 24, 130);

    c = panel(scr, 20, 84, 440, 250, C_CARD, 24);
    txt(c, "MCU", C_ACCENT, 22, 16, 70);
    txt(c, "STM32F407ZG  168MHz", C_TEXT, 22, 42, 100);
    txt(c, "Panel", C_ACCENT, 22, 88, 70);
    txt(c, "OTM8009A 480x800 / GT911", C_TEXT, 22, 114, 100);
    txt(c, "Storage", C_ACCENT, 22, 160, 70);
    txt(c, "W25Q128 16MB SPI flash", C_TEXT, 22, 186, 100);
    txt(c, "UI", C_ACCENT, 22, 214, 70);

    c = panel(scr, 20, 348, 440, 210, C_CARD2, 24);
    txt(c, "LVGL 9.6.0 + FreeRTOS", C_TEXT, 22, 18, 100);
    snprintf(buf, sizeof(buf), "build %s", __DATE__);
    txt(c, buf, C_MUTED, 22, 52, 70);
    snprintf(buf, sizeof(buf), "PSRAM free %lu KB",
             (unsigned long)(os_heap_free() / 1024U));
    txt(c, buf, C_MUTED, 22, 80, 70);
    snprintf(buf, sizeof(buf), "weather %s / %s",
             weather_has_credentials() ? "wifi set" : "no wifi",
             weather_get_city());
    txt(c, buf, C_MUTED, 22, 108, 70);
    txt(c, "serial: lcd | album | wifi | city", C_MUTED, 22, 140, 70);

    {
        lv_obj_t *b = lv_button_create(scr);

        lv_obj_set_pos(b, 20, 690);
        lv_obj_set_size(b, 440, 68);
        lv_obj_set_style_radius(b, 18, 0);
        lv_obj_set_style_bg_color(b, C_CARD, 0);
        lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
        lv_obj_set_style_shadow_width(b, 0, 0);
        lv_obj_add_event_cb(b, goto_home, LV_EVENT_CLICKED, NULL);
        lv_obj_t *l = lv_label_create(b);
        lv_label_set_text(l, "Back");
        lv_obj_set_style_text_font(l, &lv_font_montserrat_20, 0);
        lv_obj_set_style_text_color(l, C_TEXT, 0);
        lv_obj_center(l);
    }
}

/* ===================== 入口 ===================== */

void lv_demo_run(void)
{
    s_scr_home    = NULL;
    s_scr_weather = NULL;
    s_scr_album   = NULL;
    s_scr_city    = NULL;
    s_scr_about   = NULL;
    s_last_state  = WEATHER_IDLE;

    if (weather_init() != 0) {
        os_printf("ui: weather init failed\r\n");
    }

    /* gif 必须在 build_home 之前初始化：build_home 里要拿 gif_image()
     * 绑到 image 控件上，此时还没数据就只能显示 "no gif"。 */
    if (gif_init() != 0) {
        os_printf("ui: no gif data (send with `gif` over serial)\r\n");
    }

    build_home();
    build_weather();
    build_city();
    build_album();
    build_about();

    lv_screen_load(s_scr_home);

    lv_timer_create(clock_cb, 500, NULL);
    lv_timer_create(weather_poll_cb, 250, NULL);

    /* GIF：100ms 一帧，和原 gif 的帧间隔一致 */
    if (gif_image() != NULL) {
        lv_timer_create(gif_timer_cb, 100, NULL);
    }

    refresh_home_weather();
    refresh_weather_page();

    os_printf("ui: watch face ready, touch %s\r\n", LCD_TouchOK() ? "OK" : "MISSING");

    for (;;) {
        uint32_t idle = lv_timer_handler();

        os_sleep_ms((idle < 5U) ? 1U : ((idle > 20U) ? 20U : idle));
    }
}
