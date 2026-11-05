#ifndef GIF_PORT_H
#define GIF_PORT_H

#include "lvgl.h"
#include <stdint.h>

/* GIF 播放器：帧序列存在 SPI flash 的 media 分区 +6MB。
 * 原始帧约 160x123；播放时在堆里做整数 2 倍放大，LVGL 1:1 贴图。
 * gif_width/height 返回的是放大后的显示尺寸。 */

/* 读头部并加载第一帧。返回 0 成功；-1 表示 flash 里没有有效 gif。 */
int  gif_init(void);

/* 供界面显示的 image 描述符；gif_init() 失败时返回 NULL。 */
const lv_image_dsc_t *gif_image(void);

/* 每 100ms 调一次：背面缓冲凑齐完整帧再换指针上屏。必须由 UI 任务调用。 */
void gif_tick(void);

/* 绑定显示这张 gif 的 image 控件，用来取屏幕坐标做整窗直写。 */
void gif_bind(lv_obj_t *img);

/* 帧数、尺寸（调试/显示用） */
uint16_t gif_width(void);
uint16_t gif_height(void);
uint16_t gif_frames(void);

#endif
