#include "hal_uart.h"
#include "bsp_usart.h"
#include <stdarg.h>
#include <stdio.h>

/* USART1 收发字节计数：网页“模块检测”用来判断串口是否在活动。
 * 32 位读写本身原子，中断/任务里直接累加即可。 */
static volatile uint32_t s_uart_rx_bytes;
static volatile uint32_t s_uart_tx_bytes;

void hal_uart_init(void)
{
    Debug_USART_Config();
}

void hal_uart_write(const uint8_t *buf, uint32_t len)
{
    if (buf != NULL && len != 0U) {
        s_uart_tx_bytes += len;
    }
    usart_api_write((uint8_t *)buf, len);
}

uint32_t hal_uart_read(uint8_t *buf, uint32_t len)
{
    uint32_t n = usart_api_read(buf, len);
    if (n != 0U) {
        s_uart_rx_bytes += n;
    }
    return n;
}

void hal_uart_get_stats(uint32_t *rx_bytes, uint32_t *tx_bytes)
{
    if (rx_bytes != NULL) {
        *rx_bytes = s_uart_rx_bytes;
    }
    if (tx_bytes != NULL) {
        *tx_bytes = s_uart_tx_bytes;
    }
}

int hal_uart_printf(const char *fmt, ...)
{
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n > 0) {
        uint32_t len = (uint32_t)((n < (int)sizeof(buf)) ? n : (int)sizeof(buf) - 1);
        hal_uart_write((uint8_t *)buf, len);
    }
    return n;
}

void hal_uart_flush(void)
{
    waitUsartSend(DEBUG_USART);
}
