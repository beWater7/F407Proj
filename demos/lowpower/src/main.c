/*
 * 低功耗演示。独立固件，烧到 APP1，会盖住产品程序。
 *
 * 绿灯慢闪：没有人占用，空闲任务在浅睡。
 * 蓝灯常亮：work 占着名额，内核保持全速。
 * 串口命令 stop：停主时钟，KEY1 按下后回来。
 */

#include "hal_board.h"
#include "hal_cpu.h"
#include "hal_led.h"
#include "malloc.h"
#include "os_mutex.h"
#include "os_task.h"
#include "pwr_policy.h"

#include "FreeRTOS.h"
#include "task.h"
#include "stm32f4xx.h"
#include "bsp_usart.h"

#include <stdio.h>
#include <string.h>

__attribute__((aligned(8))) __EXRAM uint8_t ucHeap[configTOTAL_HEAP_SIZE];

void hard_fault_handler_c(uint32_t *stack)
{
    volatile uint32_t *cfsr = (volatile uint32_t *)0xE000ED28UL;

    printf("\r\n*** HardFault *** PC=0x%08lX CFSR=0x%08lX\r\n",
           (unsigned long)stack[6], (unsigned long)(*cfsr));
    for (;;) {
    }
}

void vApplicationIdleHook(void)
{
    pwr_idle();
}

static void work_task(void *arg)
{
    int on = 0;

    (void)arg;
    for (;;) {
        if (pwr_is_held(PWR_CLIENT_WORK)) {
            hal_led_set_color(HAL_LED_COLOR_BLUE);
        } else {
            on = !on;
            hal_led_set_color(on ? HAL_LED_COLOR_GREEN : HAL_LED_COLOR_OFF);
        }
        vTaskDelay(pdMS_TO_TICKS(500));
    }
}

static void print_help(void)
{
    printf("\r\ncommands:\r\n");
    printf("  stat          holds, sleep count\r\n");
    printf("  hold          work keeps the CPU awake\r\n");
    printf("  release       work allows idle sleep\r\n");
    printf("  sleep 0|1     idle WFI off/on\r\n");
    printf("  stop          stop clocks until KEY1\r\n");
}

static void print_stat(void)
{
    hal_board_clocks_t clk;

    hal_board_get_clocks(&clk);
    printf("hold=%lu sleep=%d wfi=%lu stop_wakes=%lu sys=%lu Hz\r\n",
           (unsigned long)pwr_hold_total(),
           pwr_sleep_enabled(),
           (unsigned long)pwr_sleep_count(),
           (unsigned long)pwr_stop_wakes(),
           (unsigned long)clk.sysclk_hz);
}

static void handle_line(char *line)
{
    if (line[0] == '\0' || strcmp(line, "help") == 0) {
        print_help();
    } else if (strcmp(line, "stat") == 0) {
        print_stat();
    } else if (strcmp(line, "hold") == 0) {
        pwr_hold(PWR_CLIENT_WORK);
        printf("hold work\r\n");
    } else if (strcmp(line, "release") == 0) {
        pwr_release(PWR_CLIENT_WORK);
        printf("release work\r\n");
    } else if (strcmp(line, "sleep 0") == 0) {
        pwr_sleep_set(0);
        printf("idle sleep off\r\n");
    } else if (strcmp(line, "sleep 1") == 0) {
        pwr_sleep_set(1);
        printf("idle sleep on\r\n");
    } else if (strcmp(line, "stop") == 0) {
        pwr_enter_stop();
    } else {
        printf("unknown: %s\r\n", line);
    }
}

static void console_task(void *arg)
{
    char line[48];
    unsigned n = 0;

    (void)arg;
    printf("\r\n=== lowpower demo ===\r\n");
    printf("green blink: idle may WFI. blue: held awake.\r\n");
    printf("stop waits for KEY1 (PA0). type help.\r\n");
    print_stat();

    for (;;) {
        if (USART_GetFlagStatus(DEBUG_USART, USART_FLAG_RXNE) == RESET) {
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }
        char ch = (char)(USART_ReceiveData(DEBUG_USART) & 0xFF);
        if (ch == '\r' || ch == '\n') {
            line[n] = '\0';
            n = 0;
            handle_line(line);
            continue;
        }
        if (ch == 0x08 || ch == 0x7F) {
            if (n > 0) {
                n--;
            }
            continue;
        }
        if (n + 1 < sizeof(line)) {
            line[n++] = ch;
        }
    }
}

int main(void)
{
    hal_board_init();
    pwr_policy_init();
    hal_cpu_irq_enable();

    if (os_task_spawn("work", work_task, NULL, 256, TASK_PRIORITY_NORMAL) == NULL ||
        os_task_spawn("console", console_task, NULL, 512, TASK_PRIORITY_NORMAL) == NULL) {
        printf("task create fail\r\n");
        for (;;) {
        }
    }

    os_scheduler_start();
    for (;;) {
    }
}
