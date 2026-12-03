/*
 * main.c — USB Host (OTG_FS + MSC) 演示固件
 *
 * 独立固件，烧到内部 Flash APP1（0x08008000），会顶替产品程序。
 * 插上 U 盘后自动枚举并挂成 FatFs 卷 "0:"，串口命令见 usbhelp。
 *
 * 与产品固件的关系：共用 platform/ 的板级驱动和 app/User/app 的通用
 * 运行层（osHal、shell 的 USART 初始化、malloc），但不链接网络 / HTTP /
 * OTA，也不改产品版的 FatFs diskio。
 */

#include "hal_board.h"
#include "hal_cpu.h"
#include "hal_rtc.h"
#include "os_task.h"
#include "os_debug.h"
#include "os_mutex.h"
#include "malloc.h"
#include "rx_data_queue.h"
#include "shell_src.h"
#include "shell_control.h"
#include "USART.h"
#include "usb_host.h"

#include "FreeRTOS.h"
#include "task.h"

#include "ff.h"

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

/* IWDG 在 hal_board_init() 末尾打开，约 8 秒。
 * USB 轮询任务和 shell 任务都在跑，空闲钩子负责喂狗。 */
void vApplicationIdleHook(void)
{
    hal_board_feed_watchdog();
}

/* FatFs 写文件时要时间戳。RTC 没设过就退回一个固定值，
 * 不能直接返回 0，否则目录项的时间是 1980-00-00 这种非法值。 */
DWORD get_fattime(void)
{
    hal_rtc_time_t t;

    if (hal_rtc_get_time(&t) == 0 && t.year >= 1980 && t.year <= 2107) {
        return ((DWORD)(t.year - 1980) << 25)
             | ((DWORD)(t.month & 0x0F) << 21)
             | ((DWORD)(t.day & 0x1F) << 16)
             | ((DWORD)(t.hour & 0x1F) << 11)
             | ((DWORD)(t.minute & 0x3F) << 5)
             | ((DWORD)(t.second >> 1) & 0x1F);
    }
    return ((DWORD)(2020 - 1980) << 25) | ((DWORD)1 << 21) | ((DWORD)1 << 16);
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

    os_printf("\r\n=== USB Host (OTG_FS + MSC) demo ===\r\n");

    /* USB 初始化必须放在调度器启动之后，不能放 main()。
     * 1) ST 的 USB 库用 TIM2 中断做 USB_OTG_BSP_mDelay/uDelay；
     * 2) os_mutex_init() -> xSemaphoreCreateMutex() 会进出 FreeRTOS 临界区。
     * 调度器启动前 uxCriticalNesting 是 0xaaaaaaaa 哨兵值，临界区嵌套退不回来，
     * BASEPRI 会一直保持屏蔽，TIM2（优先级 5）和 OTG_FS 中断都进不来。
     * 结果就是 USBH_Init 的延时死等，8 秒后被 IWDG 复位，表现为循环重启。
     * 产品版 app 也是在任务里初始化 USB。 */
    usb_host_init();

    os_printf("plug a U-disk into the OTG port; it mounts as FatFs %s\r\n", "0:");
    os_printf("command: usbhelp\r\n");
    os_printf("%s", SHELL_PROMPT);

    os_task_spawn("usb_host", usb_host_task, NULL, 1024, TASK_PRIORITY_NORMAL);
    /* shell 栈给足：ls 的 DIR 带长文件名缓冲，cat/write 还要过 FatFs */
    os_task_spawn("usbshell", demo_shell_task, NULL, 2048, TASK_PRIORITY_NORMAL);
    os_task_exit();
}

int main(void)
{
    /* 串口 / LED / 按键 / 时基 / TIM3 / RTC / PSRAM / SPI Flash / 看门狗 */
    hal_board_init();

    /* loader 跳转前 __disable_irq()，APP 入口 PRIMASK=1。
     * 这里先开 PRIMASK；BASEPRI 不用管，xPortStartScheduler() 会归零。 */
    hal_cpu_irq_enable();

    /* shell 框架 + 本 demo 的命令注册（usb_shell.c 的 shell_conteol_register）。
     * 这里只注册命令和接收队列，不碰 USB。 */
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
