/**
 * 手写数字演示的入口。
 *
 * 这是一块独立固件，烧到内部 Flash 的 APP1，会盖住产品程序。
 * 它只负责把屏点亮，然后把触摸写字交给 ui.c，把识别交给 nn.c。
 * 没有网络，也没有 LVGL。
 */

#include "hal_board.h"
#include "hal_cpu.h"
#include "os_task.h"
#include "os_mutex.h"
#include "bsp_lcd.h"
#include "malloc.h"

#include "FreeRTOS.h"

#include <stdio.h>

/* FreeRTOS 的堆放在外部 PSRAM。配置要求由应用提供这块内存。 */
__attribute__((aligned(8))) __EXRAM uint8_t ucHeap[configTOTAL_HEAP_SIZE];

void hard_fault_handler_c(uint32_t *stack)
{
    volatile uint32_t *cfsr = (volatile uint32_t *)0xE000ED28UL;
    volatile uint32_t *hfsr = (volatile uint32_t *)0xE000ED2CUL;

    printf("\r\n*** HardFault ***\r\n");
    printf("PC=0x%08lX CFSR=0x%08lX HFSR=0x%08lX\r\n",
           (unsigned long)stack[6],
           (unsigned long)(*cfsr),
           (unsigned long)(*hfsr));
    for (;;) {
    }
}

void vApplicationIdleHook(void)
{
    hal_board_feed_watchdog();
}

void digit_ui_run(void);

static void digit_task(void *arg)
{
    (void)arg;
    printf("\r\n=== digit demo ===\r\n");
    printf("panel: %ux%u\r\n",
           (unsigned)LCD_GetWidth(), (unsigned)LCD_GetHeight());
    digit_ui_run();
}

int main(void)
{
    hal_board_init();

    /* 自检彩条会盖住写字板。这块屏从第一帧起就归写字界面。 */
    LCD_SetBootSelftest(0);
    if (LCD_Init() != 0) {
        printf("LCD init failed\r\n");
    }

    hal_cpu_irq_enable();

    if (os_task_spawn("digit", digit_task, NULL, 1536, TASK_PRIORITY_NORMAL) == NULL) {
        printf("create digit task fail\r\n");
        for (;;) {
        }
    }

    os_scheduler_start();
    for (;;) {
        hal_board_delay_ms(100);
    }
}
