/*
 * usb_dev_shell.c — device demo 的串口命令（板载 USART1，115200）
 *
 * 这里的串口是 CH340 那个 USB 转串口（PA9/PA10），不是 OTG 口。
 * 板子的 Micro-USB（PA11/PA12）接电脑后：
 *   - 出现一个 COM 口（CDC ACM），发什么回什么
 *   - 出现一个 32 KB 的可移动磁盘（MSC），首次使用需要格式化
 */

#include <string.h>

#include "shell_src.h"
#include "shell_control.h"
#include "usb_util.h"
#include "usb_def.h"
#include "usb_dev_cherry.h"

static const char *speed_name(uint8_t speed)
{
    switch (speed) {
        case USB_SPEED_LOW:   return "low (1.5Mbps)";
        case USB_SPEED_FULL:  return "full (12Mbps)";
        case USB_SPEED_HIGH:  return "high (480Mbps)";
        default:              return "unknown";
    }
}

static void cmd_help(void *arg)
{
    (void)arg;
    printk("\r\nusb (device) commands:\r\n");
    printk("  usb              device state and counters\r\n");
    printk("  usbecho <text>   send a line to the PC over CDC\r\n");
    printk("  usbhelp          this help\r\n");
    printk("%s", SHELL_PROMPT);
}

static void cmd_usb(void *arg)
{
    usb_dev_stats_t st;

    (void)arg;

    usb_dev_get_stats(&st);

    printk("\r\nusb_dev: configured=%d speed=%s dtr=%d suspended=%d\r\n",
           usb_dev_configured() ? 1 : 0,
           speed_name(usb_dev_speed()),
           usb_dev_dtr() ? 1 : 0,
           usb_dev_suspended() ? 1 : 0);
    printk("  CDC  rx=%lu tx=%lu dropped=%lu\r\n",
           (unsigned long)st.cdc_rx_bytes,
           (unsigned long)st.cdc_tx_bytes,
           (unsigned long)st.cdc_dropped);
    printk("  MSC  %lu KB (%lu x %lu B) read=%lu write=%lu\r\n",
           (unsigned long)((st.msc_block_count * st.msc_block_size) / 1024U),
           (unsigned long)st.msc_block_count,
           (unsigned long)st.msc_block_size,
           (unsigned long)st.msc_reads,
           (unsigned long)st.msc_writes);
    printk("%s", SHELL_PROMPT);
}

static void cmd_echo(void *arg)
{
    char *p = (char *)arg;
    char line[80];
    int ret;

    /* 第一个 token 是命令名 */
    while (*p != '\0' && *p != ' ') {
        p++;
    }
    while (*p == ' ') {
        p++;
    }

    strncpy(line, p, sizeof(line) - 3U);
    line[sizeof(line) - 3U] = '\0';
    strcat(line, "\r\n");

    ret = usb_dev_cdc_send((const uint8_t *)line, (uint32_t)strlen(line));
    if (ret == 0) {
        printk("\r\nusbecho: sent %u byte(s)\r\n%s", (unsigned)strlen(line), SHELL_PROMPT);
    } else {
        printk("\r\nusbecho: fail %d (configured=%d busy=%d)\r\n%s",
               ret, usb_dev_configured() ? 1 : 0, (ret == -2) ? 1 : 0, SHELL_PROMPT);
    }
}

/* shell_init_all() -> shell_conteol_register() 落到这里 */
void shell_conteol_register(void)
{
    shell_register_command("usb", cmd_usb);
    shell_register_command("usbecho", cmd_echo);
    shell_register_command("usbhelp", cmd_help);
}
