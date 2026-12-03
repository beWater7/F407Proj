#ifndef WEB_TERM_H
#define WEB_TERM_H

#include <stdint.h>

/* 网页终端和串口、telnet 用同一个 shell。
 * 浏览器不能自己去连 23 端口，所以按键先排队，另有任务再调用 shell_input。
 * 回显走串口输出函数，命令打印走 printk，两边都抄进环形缓冲，页面来取。 */

void webterm_init(void);
void webterm_start(void);

/* 把已经要送给人看的字节抄一份。调度器还没起来、或还在中断里时直接丢掉。
 *
 * 声明为弱符号：demo 固件不链接 web_term.c，符号解析为 NULL，
 * 调用方用 `if (webterm_capture)` 判断即可退化成空实现；
 * 产品固件链接了 web_term.c，仍然是强符号，行为不变。 */
void webterm_capture(const void *data, unsigned len) __attribute__((weak));

/* 从 *cursor 起拷最多 cap 字节。落后超过一圈时从环里还在的最老字节开始，*skipped 置 1。 */
unsigned webterm_copy(uint32_t *cursor, unsigned char *dst, unsigned cap, int *skipped);

/* 把按键放进队列。放不下返回 -1。不要在 tcpip 线程里直接调 shell_input。 */
int webterm_type(const char *data, unsigned len);

/* 串口任务和网页任务都会喂同一个 shell，进 shell_input 前先串行。 */
void webterm_shell_enter(void);
void webterm_shell_leave(void);

#endif
