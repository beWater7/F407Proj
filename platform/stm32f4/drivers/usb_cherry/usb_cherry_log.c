/*
 * usb_cherry_log.c — CherryUSB 的日志输出（ISR 安全）
 *
 * 为什么不用 os_printf()：
 *   os_print_buf_begin() 在中断上下文里会调用 os_mutex_trylock()，
 *   而 FreeRTOS 不允许在 ISR 里 take 互斥量。CherryUSB 的 device 栈默认
 *   在中断里处理 EP0 / MSC，任何一条 USB_LOG_* 都可能从 ISR 打出来，
 *   所以这里直接走轮询 UART，不碰锁、不碰堆。
 */

#include <stdarg.h>
#include <stdio.h>
#include <stdint.h>

#include "hal_uart.h"

void usb_cherry_log(const char *fmt, ...)
{
    char buf[128];
    va_list ap;
    int n;

    va_start(ap, fmt);
    n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);

    if (n > 0) {
        uint32_t len = (n < (int)sizeof(buf)) ? (uint32_t)n : (uint32_t)sizeof(buf) - 1U;
        hal_uart_write((const uint8_t *)buf, len);
    }
}
