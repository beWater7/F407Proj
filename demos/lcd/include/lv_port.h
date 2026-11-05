#ifndef LV_PORT_H
#define LV_PORT_H

#include "lvgl.h"

/* 显示端口：FSMC 并口屏，PARTIAL 模式，480x40 行缓冲 */
lv_display_t *lv_port_disp_init(void);

/* 输入端口：GT911 电容触控 */
lv_indev_t *lv_port_indev_init(void);

#endif
