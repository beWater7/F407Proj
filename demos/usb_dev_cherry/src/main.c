/*
 * main.c — CherryUSB device 演示固件（CDC ACM + MSC）
 *
 * 独立固件，烧到内部 Flash APP1（0x08008000，352 KB），会顶替产品程序。
 * 硬件用板上 Micro-USB（PA11/PA12，OTG_FS 全速）。
 *
 * 注意：Micro-USB 和 USB HOST 的 Type-A 座共用 D+/D-，做 device 时
 *       不要往 HOST 口插 U 盘。
 */

#include "hal_board.h"
#include "hal_cpu.h"
#include "os_task.h"
#include "os_mutex.h"
#include "os_debug.h"
#include "malloc.h"
#include "rx_data_queue.h"
#include "shell_src.h"
#include "shell_control.h"
#include "USART.h"
#include "usb_dev_cherry.h"

#include "FreeRTOS.h"
#include "task.h"

#include <stdio.h>
#include <string.h>

/* FreeRTOS heap_4 的堆区，和产品版一样放在外部 PSRAM 的 EXRAM 段 */
__attribute__((aligned(8))) __EXRAM uint8_t ucHeap[configTOTAL_HEAP_SIZE];

/* stm32f4xx_it.c 的 HardFault_Handler 汇编跳到这里 */
void hard_fault_handler_c(uint32_t *stack)
{
    volatile uint32_t *cfsr = (volatile uint32_t *)0xE000ED28UL;

    printf("\r\n*** HardFault *** PC=0x%08lX CFSR=0x%08lX\r\n",
           (unsigned long)stack[6], (unsigned long)(*cfsr));
    for (;;) {
    }
}

/* IWDG 在 hal_board_init() 末尾打开，约 8 秒；空闲钩子负责喂狗 */
void vApplicationIdleHook(void)
{
    hal_board_feed_watchdog();
}

/* 串口 shell：USART1 中断把字节写进 rx_queue，这里取出来交给 shell 解析 */
static void demo_shell_task(void *arg)
{
    QUEUE_DATA_TYPE *rx_data;

    (void)arg;
    for (;;) {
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

static void demo_main_task(void *arg)
{
    (void)arg;

    os_printf("\r\n=== CherryUSB device demo (CDC ACM + MSC) ===\r\n");

    /* 必须在调度器启动之后：USB 中断里会调用 FreeRTOS 的 FromISR API，
     * 也会走 os_mutex_* 的 FreeRTOS 临界区。 */
    usb_dev_init();

    os_printf("plug the Micro-USB port into a PC:\r\n");
    os_printf("  - a COM port (CDC ACM, bytes are echoed back)\r\n");
    os_printf("  - a 32 KB removable disk (MSC, format it on first use)\r\n");
    os_printf("command: usbhelp\r\n");
    os_printf("%s", SHELL_PROMPT);

    os_task_spawn("usbshell", demo_shell_task, NULL, 2048, TASK_PRIORITY_NORMAL);
    os_task_exit();
}

int main(void)
{
    /* 串口 / LED / 按键 / 时基 / TIM3 / RTC / PSRAM / SPI Flash / 看门狗 */
    hal_board_init();

    /* loader 跳转前 __disable_irq()，APP 入口 PRIMASK=1 */
    hal_cpu_irq_enable();

    /* shell 框架 + 本 demo 的命令注册（usb_dev_shell.c） */
    shell_init_all();

    if (os_task_spawn("main", demo_main_task, NULL, 1024, TASK_PRIORITY_NORMAL) == NULL) {
        printf("create main task fail!\r\n");
        for (;;) {
        }
    }

    os_scheduler_start();

    for (;;) {
        hal_board_delay_ms(100);
    }
}
