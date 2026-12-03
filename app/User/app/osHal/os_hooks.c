#include "FreeRTOS.h"
#include "task.h"
#include "hal_uart.h"
#include "stm32f4xx.h"
#include <string.h>

/* sysmon 任务读取/清零，落一条 EXCEPTION 日志 */
volatile uint32_t g_malloc_fail_cnt = 0;

static void hook_uart_puts(const char *s)
{
    if (s != NULL) {
        hal_uart_write((const uint8_t *)s, (uint32_t)strlen(s));
    }
}

/* post.c 在尝试大块 OTA 缓冲前把这个置上。失败应回到调用方改走流式写入，不能在这里停机。 */
__attribute__((weak)) int ota_malloc_fail_is_soft(void)
{
    return 0;
}

void vApplicationStackOverflowHook(TaskHandle_t xTask, char *pcTaskName)
{
    (void)xTask;
    taskDISABLE_INTERRUPTS();
    hook_uart_puts("\r\n*** stack overflow: ");
    hook_uart_puts(pcTaskName != NULL ? pcTaskName : "?");
    hook_uart_puts("\r\n");

    /* 故障上下文里不写 SPI：在 RTC 备份寄存器留标记，下次启动落异常日志。
     * DR5/DR6 未被 reset_reason.c 使用（DR0 RTC 标记，DR1~DR4 复位历史）。 */
    RCC_APB1PeriphClockCmd(RCC_APB1Periph_PWR, ENABLE);
    PWR_BackupAccessCmd(ENABLE);
    RTC_WriteBackupRegister(RTC_BKP_DR6, 0x534F0001u); /* "SO" stack overflow */
    NVIC_SystemReset();
    for (;;) {
    }
}

void vApplicationMallocFailedHook(void)
{
    /* 本板 PSRAM 已修复，堆在 PSRAM（960KB）。httpd 的发送缓冲仍是
     * "先申请 sndbuf 大小、失败再减半"的预期路径，失败不能停机。
     * 这里累计次数，由 sysmon 落一条异常日志。 */
    static uint8_t s_reported;

    if (ota_malloc_fail_is_soft()) {
        return;
    }
    g_malloc_fail_cnt++;
    if (!s_reported) {
        s_reported = 1;
        hook_uart_puts("\r\n*** malloc failed (return NULL)\r\n");
    }
}
