#ifndef __USART__H
#define __USART__H

#include <stdint.h>
#include "shell_src.h"

void USART1_puts(const char *strbuf, unsigned short len);

/* 串口 shell 初始化：建接收队列、初始化 shell 框架、注册命令。
 * 命令注册走 shell_conteol_register()，产品版和 demo 各提供一份。 */
void shell_init_all(void);

#endif
