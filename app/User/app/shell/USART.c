#include "USART.h"
#include "hal_uart.h"
#include "shell_src.h"
#include "shell_control.h"
#include "rx_data_queue.h"
#include "web_term.h"

void USART1_puts(const char *strbuf, unsigned short len)
{
    if (strbuf == NULL || len == 0) {
        return;
    }
    /* 命令行回显走这里，不走 printk。网页终端要看到按键和提示符，就在这里抄一份。
     * demo 固件不带 web_term.c，弱符号为 NULL，直接跳过。 */
    if (webterm_capture) {
        webterm_capture(strbuf, len);
    }
    hal_uart_write((const uint8_t *)strbuf, (uint32_t)len);
}

void shell_init_all(void)
{
    rx_queue_init();
    shell_init("STM32F407 >", USART1_puts);
    shell_input_init(&shellx, USART1_puts);
    shell_conteol_register();
}
