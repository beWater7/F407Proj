/**
 * lv_port_indev.c — LVGL 输入端口：GT911 电容触控
 *
 * LCD_TouchRead() 是轮询式接口：有新触点时返回 1 并给出坐标，否则返回 0。
 * 关键坑：GT911 只在触点"有变化"时才更新寄存器；手指按住不动时
 * LCD_TouchRead() 一直返回 0，看起来像已经松手。
 * 如果直接把 0 当成 RELEASED，就会出现：
 *   - 手指刚按下就触发一次点击（位置是按下点）
 *   - 手指稍微移动又收到新数据，再触发一次点击
 * 所以这里保留最后一次按下的坐标，并在"无新数据"时维持 PRESSED
 * 一小段时间（LV_INDEV_HOLD_MS），超时才判定为松手。
 */

#include "lvgl.h"
#include "bsp_lcd.h"

#include "FreeRTOS.h"
#include "task.h"

/* 无新数据时维持"按下"的时长。40ms 略大于 LVGL 默认 30ms 刷新周期，
 * 又能让正常松手在 1~2 帧内被识别。 */
#define LV_INDEV_HOLD_MS   40U

static lv_indev_t *s_indev;
static uint8_t     s_pressed;
static int32_t     s_last_x;
static int32_t     s_last_y;
static TickType_t  s_last_seen;

static void indev_read_cb(lv_indev_t *indev, lv_indev_data_t *data)
{
    uint16_t x = 0;
    uint16_t y = 0;
    int      got;

    (void)indev;

    if (!LCD_TouchOK()) {
        data->state = LV_INDEV_STATE_RELEASED;
        s_pressed = 0U;
        return;
    }

    got = LCD_TouchRead(&x, &y);
    if (got) {
        s_pressed  = 1U;
        s_last_x   = (int32_t)x;
        s_last_y   = (int32_t)y;
        s_last_seen = xTaskGetTickCount();
    } else if (s_pressed) {
        TickType_t idle = xTaskGetTickCount() - s_last_seen;

        if (idle > pdMS_TO_TICKS(LV_INDEV_HOLD_MS)) {
            s_pressed = 0U;     /* 真的松手了 */
        }
    }

    if (s_pressed) {
        data->state   = LV_INDEV_STATE_PRESSED;
        data->point.x = s_last_x;
        data->point.y = s_last_y;
    } else {
        data->state   = LV_INDEV_STATE_RELEASED;
        data->point.x = s_last_x;
        data->point.y = s_last_y;
    }
}

lv_indev_t *lv_port_indev_init(void)
{
    s_pressed = 0U;
    s_last_x  = 0;
    s_last_y  = 0;

    s_indev = lv_indev_create();
    if (s_indev == NULL) {
        return NULL;
    }

    lv_indev_set_type(s_indev, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(s_indev, indev_read_cb);
    return s_indev;
}
