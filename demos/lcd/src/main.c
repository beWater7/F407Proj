/**
 * main.c — LCD 演示固件入口
 *
 * 目标：只点亮屏 + 提供相册/动画，不链接网络、HTTP、OTA。
 * 与产品固件（app/）的关系：
 *   - 共用 platform/ 的板级驱动与 app/User/app 里的通用运行层
 *     （osHal、flashMng、dts、shell 的 USART 初始化）
 *   - 不共用 app/User/app/main.c 与 shell_control.c，所以这里的启动链更短
 *
 * 烧录到内部 Flash APP1（0x08008000, 352KB），直接顶替产品固件；
 * 恢复产品版重烧 dist/upg.bin 即可。
 */

#include "hal_board.h"
#include "hal_cpu.h"
#include "os_task.h"
#include "os_debug.h"
#include "os_mutex.h"
#include "flash_manage.h"
#include "rx_data_queue.h"
#include "shell_src.h"
#include "USART.h"
#include "bsp_lcd.h"
#include "typedef.h"

#include "lcd_demo.h"
#include "lv_port.h"
#include "malloc.h"
#include "FreeRTOS.h"
#include "task.h"

#include <stdio.h>

/* FreeRTOS heap_4 的堆区。产品版放在 PSRAM（link_app1.ld 的 EXRAM 段），
 * 这里保持一致：demo 也要给相册按带缓冲分配几十 KB。 */
__attribute__((aligned(8))) __EXRAM uint8_t ucHeap[configTOTAL_HEAP_SIZE];

/* stm32f4xx_it.c 的 HardFault_Handler 汇编跳到这里。
 * 打印异常栈帧 + CFSR/HFSR：3KB 栈跑 printf 时最容易栈溢出，
 * 只有 PC 值很难判断，加上故障类型一眼能看出是总线错还是栈错。 */
void hard_fault_handler_c(uint32_t *stack)
{
    volatile uint32_t *cfsr  = (volatile uint32_t *)0xE000ED28UL;
    volatile uint32_t *hfsr  = (volatile uint32_t *)0xE000ED2CUL;
    volatile uint32_t *mmfar = (volatile uint32_t *)0xE000ED34UL;
    volatile uint32_t *bfar  = (volatile uint32_t *)0xE000ED38UL;
    uint32_t c = *cfsr;
    uint32_t h = *hfsr;

    printf("\r\n*** HardFault ***\r\n");
    printf("R0 =0x%08lX R1 =0x%08lX R2 =0x%08lX R3 =0x%08lX\r\n",
           (unsigned long)stack[0], (unsigned long)stack[1],
           (unsigned long)stack[2], (unsigned long)stack[3]);
    printf("R12=0x%08lX LR =0x%08lX PC =0x%08lX PSR=0x%08lX\r\n",
           (unsigned long)stack[4], (unsigned long)stack[5],
           (unsigned long)stack[6], (unsigned long)stack[7]);
    printf("CFSR=0x%08lX HFSR=0x%08lX MMFAR=0x%08lX BFAR=0x%08lX\r\n",
           (unsigned long)c, (unsigned long)h,
           (unsigned long)*mmfar, (unsigned long)*bfar);
    if (c & (1UL << 9)) {
        printf("  -> PRECISERR: bad data access at 0x%08lX\r\n",
               (unsigned long)*bfar);
    }
    if (c & (1UL << 12)) {
        printf("  -> STKERR: fault during exception stacking (stack overflow?)\r\n");
    }
    if (h & (1UL << 1)) {
        printf("  -> FORCED: escalated from a configurable fault\r\n");
    }
    for (;;) {
    }
}

#ifndef LCD_DEMO_AUTO_UI
#define LCD_DEMO_AUTO_UI 1   /* 上电后自动进菜单，0 = 只留 shell 命令 */
#endif

/* IWDG 在 hal_board_init() 末尾就打开了，复位后一直跑。
 * 产品版在 main.c 里靠空闲钩子喂狗，demo 也得有一份，否则 8 秒后复位。 */
void vApplicationIdleHook(void)
{
    hal_board_feed_watchdog();
}

/* shell 输入队列由 platform/stm32f4/drivers/usart/rx_data_queue.c 提供，
 * USART1 中断把收到的字节写进去，这里取出来交给 shell 解析。 */
static void demo_shell_task(void *arg){
    QUEUE_DATA_TYPE *rx_data;

    (void)arg;
    FOREVER {
        rx_data = cbRead((QueueBuffer *)&rx_queue);
        if (rx_data != NULL && rx_data->head != NULL && rx_data->len > 0) {
            shell_input(&shellx, (char *)rx_data->head, (int)rx_data->len);
            rx_data->len = 0;
            cbReadFinish((QueueBuffer *)&rx_queue);
        } else {
            os_sleep_ms(20);
        }
    }
}

/* 启动后自动进 LVGL 界面。界面循环自己占住这个任务，
 * 串口 shell 仍在另一个任务里可用。 */
static uint32_t lv_tick_cb(void)
{
    return (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);
}

static void demo_ui_task(void *arg)
{
    (void)arg;

    /* LVGL 渲染 + 控件树在同一任务里跑，2KB 栈不够；
     * 这里的 stack_words 以 4 字节为单位，2048 => 8KB。 */
    lv_init();
    lv_tick_set_cb(lv_tick_cb);

    os_printf("ui: lv_init ok\r\n");

    if (lv_port_disp_init() == NULL) {
        os_printf("ui: lv_port_disp_init failed\r\n");
        os_task_exit();
    }
    os_printf("ui: display %dx%d\r\n",
              (int)LCD_GetWidth(), (int)LCD_GetHeight());

    if (lv_port_indev_init() == NULL) {
        os_printf("ui: lv_port_indev_init failed\r\n");
        os_task_exit();
    }
    os_printf("ui: indev %s\r\n", LCD_TouchOK() ? "ok" : "missing");

    lv_demo_run();              /* 不返回 */
    os_task_exit();
}

static void demo_main_task(void *arg)
{
    (void)arg;

    os_printf("\r\n=== LCD demo (LVGL UI) ===\r\n");
    os_printf("panel: %ux%u ctrl=0x%04X\r\n",
              (unsigned)LCD_GetWidth(), (unsigned)LCD_GetHeight(),
              (unsigned)LCD_GetCtrl());

    os_task_spawn("shell", demo_shell_task, NULL, 384, TASK_PRIORITY_NORMAL);

#if LCD_DEMO_AUTO_UI
    os_task_spawn("ui", demo_ui_task, NULL, 2048, TASK_PRIORITY_NORMAL);
#endif

    os_printf("shell: lcd | lcd ui | album | album info\r\n");

    os_task_exit();
}

int main(void)
{
    /* 串口 / LED / 按键 / 时基 / RTC / PSRAM / SPI Flash / 看门狗。
     * 注意 hal_board_init() 不碰 LCD：那块屏只属于本 demo。 */
    hal_board_init();

    /* LCD 初始化。顺序要求（见 bsp_lcd.h）：
     *   FSMC_SRAM_Init() 之后  —— PSRAM 与屏共用 FSMC 数据/控制线
     *   CPU_TS_TmrInit() 之后  —— 复位时序用 DWT 微秒延时
     * 两者都在 hal_board_init() 里做完了，所以放在这里即可。
     * 关掉驱动自带的自检画面：这块屏从第一帧起就归 LVGL 管。 */
    LCD_SetBootSelftest(0);
    if (LCD_Init() != 0) {
        os_printf(KERN_WARN "LCD: init failed, continue\r\n");
    }

    /* 分区表：SPI 里的 dtb 优先，失败回落 flash_part_table.c 的编译期默认值。
     * 相册读写 media 分区，必须先做完这一步。 */
    dev_init();
    spi_flash_region_init();

    /* shell 框架 + 命令注册（命令在 lcd_shell.c 的 shell_conteol_register） */
    shell_init_all();

    hal_cpu_irq_enable();

    if (os_task_spawn("main", demo_main_task, NULL, 512, 4) == NULL) {
        printf("create main task fail!\r\n");
        for (;;) {
        }
    }

    os_scheduler_start();

    for (;;) {
        hal_board_delay_ms(100);
    }
}
