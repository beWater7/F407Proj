/*
 * lv_conf.h — LVGL 9.6 在 F407 + 480x800 并口屏上的最小配置
 *
 * 通过 -DLV_CONF_INCLUDE_SIMPLE + -I demos/lcd/include 引入。
 * 只打开界面实际用到的模块，把 Flash 压到 250KB 左右（APP1 槽 352KB）。
 * 内存不放在 LVGL 静态数组里，而是交给 lv_port_mem.c 走 PSRAM 堆。
 */
#ifndef LV_CONF_H
#define LV_CONF_H

/* ---- 颜色与刷新 ---- */
/* v9.6 起用 COLOR_FORMAT，LV_COLOR_DEPTH 只为兼容旧配置保留 */
#define LV_COLOR_FORMAT_DEFAULT LV_COLOR_FORMAT_RGB565
#define LV_DEF_REFR_PERIOD      30      /* ms，约 33fps 上限 */

/* ---- 系统 ---- */
#define LV_USE_OS               LV_OS_NONE
#define LV_USE_STDLIB_MALLOC    LV_STDLIB_CUSTOM
#define LV_USE_STDLIB_STRING    LV_STDLIB_BUILTIN
#define LV_USE_STDLIB_SPRINTF   LV_STDLIB_BUILTIN

/* ---- 调试（量产全关，省 Flash）---- */
#define LV_USE_LOG              0
#define LV_USE_ASSERT_NULL      0
#define LV_USE_ASSERT_MALLOC    0
#define LV_USE_ASSERT_MEM_INTEGRITY 0
#define LV_USE_ASSERT_OBJ       0
#define LV_USE_ASSERT_STYLE     0
#define LV_USE_SYSMON           0
#define LV_USE_OBSERVER         0
#define LV_USE_PERF_MONITOR     0
#define LV_USE_MEM_MONITOR      0

/* ---- 绘制 ---- */
#define LV_USE_DRAW_SW          1
#define LV_USE_DRAW_SW_COMPLEX_GRADIENTS 0
#define LV_DRAW_SW_SHADOW_CACHE_SIZE 0

/* ---- 布局 ---- */
#define LV_USE_FLEX             0
#define LV_USE_GRID             0

/* ---- 主题 ---- */
/* 界面每个对象都显式设了背景/圆角/字体，不依赖默认主题，省掉十几 KB */
#define LV_USE_THEME_DEFAULT    0
#define LV_USE_THEME_SIMPLE     0
#define LV_USE_THEME_MONO       0

/* ---- 字体 ----
 * 只保留一档 20px：Flash 只剩几 KB，14px 那份要占 13.6KB。
 * 小字用 transform_scale 缩到 70%，大字放大到 250~300%，
 * 表盘的大号时间就是这么来的。 */
#define LV_FONT_MONTSERRAT_14   0
#define LV_FONT_MONTSERRAT_20   1
#define LV_FONT_MONTSERRAT_28   0
#define LV_FONT_MONTSERRAT_40   0
#define LV_FONT_DEFAULT         &lv_font_montserrat_20

/* ---- 控件：只保留界面用到的 ---- */
#define LV_USE_LABEL            1
#define LV_USE_BUTTON           1
#define LV_USE_BAR              0
#define LV_USE_ARC              0
#define LV_USE_IMAGE            1
#define LV_USE_IMAGEBUTTON      0
#define LV_USE_CANVAS           0
#define LV_USE_CHART            0
#define LV_USE_TABLE            0
#define LV_USE_TEXTAREA         0
#define LV_USE_KEYBOARD         0
#define LV_USE_LIST             0
#define LV_USE_MENU             0
#define LV_USE_TILEVIEW         0
#define LV_USE_TABVIEW          0
#define LV_USE_WIN              0
#define LV_USE_MSGBOX           0
#define LV_USE_SPAN             0
#define LV_USE_SLIDER           0
#define LV_USE_SWITCH           0
#define LV_USE_CHECKBOX         0
#define LV_USE_DROPDOWN         0
#define LV_USE_ROLLER           0
#define LV_USE_SPINBOX          0
#define LV_USE_SPINNER          0
#define LV_USE_LED              0
#define LV_USE_LINE             0
#define LV_USE_ANIMIMG          0
#define LV_USE_BUTTONMATRIX     0
#define LV_USE_ARCLABEL         0
#define LV_USE_CALENDAR         0
#define LV_USE_QRCODE           0
#define LV_USE_BARCODE          0
#define LV_USE_SCALE            0
#define LV_USE_SPINNER          0
#define LV_USE_TABVIEW          0

/* ---- 文件系统 / 外部解码器全关 ---- */
#define LV_USE_FS_STDIO         0
#define LV_USE_FS_POSIX         0
#define LV_USE_FS_FATFS         0
#define LV_USE_LODEPNG          0
#define LV_USE_LIBPNG           0
#define LV_USE_LIBJPEG_TURBO    0
#define LV_USE_FREETYPE         0
#define LV_USE_TINY_TTF         0
#define LV_USE_RLOTTIE          0
#define LV_USE_FFMPEG           0
#define LV_USE_GLTF             0
#define LV_USE_SVG              0

#endif /* LV_CONF_H */
