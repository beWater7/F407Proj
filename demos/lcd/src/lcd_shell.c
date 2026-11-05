/**
 * lcd_shell.c — LCD 演示固件的 shell 命令
 *
 * 从产品版 app/User/app/shell/shell_control.c 里搬出来的 sys_lcd / sys_album。
 * 产品版只保留硬件排障用的 lcd 子命令（diag/scan/bus/bl/touch），
 * 菜单（ui）和相册（album）归到本 demo。
 *
 * 依赖仅限 bsp_lcd + 分区表，不引入 net / http / upgrade。
 */

#include "lcd_demo.h"
#include "bsp_lcd.h"
#include "weather.h"
#include "shell_src.h"
#include "shell_control.h"

#include <stdlib.h>
#include <string.h>

/* wifi <ssid> <password>   设置 WiFi（RAM） * wifi save                写入 SPI flash（掉电保留）
 * wifi show                打印当前配置
 * city <name>              切换城市（会一并写 flash）
 * weather                  用当前城市重新抓取 */
static void demo_wifi_cmd(void *arg)
{
	char *argv[4] = {0};
	int   argc = cmdline_strtok((char *)arg, argv, 4);

	if (argc >= 3 && argv[1] != NULL && argv[2] != NULL) {
		weather_set_credentials(argv[1], argv[2]);
		weather_cred_save();
		printk("\r\nwifi: ssid=%s saved to flash\r\n", argv[1]);
		printk("run \"weather\" or \"city <name>\" to fetch\r\n");
	} else if (argc >= 2 && argv[1] != NULL && strcmp(argv[1], "save") == 0) {
		weather_cred_save();
		printk("\r\nwifi: credentials saved to flash\r\n");
	} else if (argc >= 2 && argv[1] != NULL && strcmp(argv[1], "show") == 0) {
		printk("\r\nwifi: ssid=%s city=%s creds=%s\r\n",
		       weather_has_credentials() ? "(set)" : "(none)",
		       weather_get_city(),
		       weather_has_credentials() ? "ok" : "missing");	} else {
		printk("\r\nusage:\r\n");
		printk("  wifi <ssid> <password>   set + save\r\n");
		printk("  wifi save | show\r\n");
	}
	printk("%s", SHELL_PROMPT);
}

static void demo_city_cmd(void *arg)
{
	char *argv[4] = {0};
	int   argc = cmdline_strtok((char *)arg, argv, 4);

	if (argc >= 2 && argv[1] != NULL) {
		printk("\r\nfetching weather for %s ...\r\n", argv[1]);
		weather_fetch_async(argv[1]);
		weather_cred_save();
	} else {
		int i;
		int n = weather_city_count();

		printk("\r\ncity: current=%s\r\n  built-in:", weather_get_city());
		for (i = 0; i < n; i++) {
			printk(" %s", weather_city_at(i));
		}
		printk("\r\nusage: city <name>\r\n");
	}
	printk("%s", SHELL_PROMPT);
}

static void demo_weather_cmd(void *arg)
{
	(void)arg;
	printk("\r\nfetching weather for %s ...\r\n", weather_get_city());
	weather_fetch_async(NULL);
	printk("%s", SHELL_PROMPT);
}

/* lcd          -> 重画自检画面
 * lcd diag     -> 打印 FSMC 寄存器/引脚复用状态 + 原始 ID 字节
 * lcd scan     -> 逐个 FSMC 片选试读 ID
 * lcd bus      -> 只写 PSRAM，看屏幕是否也收到（片选串线检查）
 * lcd dir N    -> 切扫描方向 0..7
 * lcd touch N  -> 轮询电容触控 N 秒
 * lcd bl [inv] -> 背光开到最大 / 翻转极性
 * lcd ui       -> 进入菜单：相册 / 动画 */
static void demo_lcd_cmd(void *arg)
{
	char *argv[4] = {0};
	int   argc = cmdline_strtok((char *)arg, argv, 4);

	if (argc >= 2 && argv[1] != NULL && strcmp(argv[1], "diag") == 0) {
		printk("\r\nLCD ctrl=0x%04X size=%ux%u\r\n",
		       (unsigned)LCD_GetCtrl(),
		       (unsigned)LCD_GetWidth(), (unsigned)LCD_GetHeight());
		LCD_DumpID();
		LCD_Diag();
		printk("%s", SHELL_PROMPT);
		return;
	}

	if (argc >= 2 && argv[1] != NULL && strcmp(argv[1], "ui") == 0) {
		printk("\r\nLVGL UI is already running on the panel.\r\n");
		printk("Use the touchscreen: Weather / Album / About\r\n");
		printk("%s", SHELL_PROMPT);
		return;
	}

	if (argc >= 3 && argv[1] != NULL && argv[2] != NULL && strcmp(argv[1], "dir") == 0) {
		printk("\r\n");
		LCD_SetScanMode((uint8_t)atoi(argv[2]));
		LCD_BusTest();
		printk("%s", SHELL_PROMPT);
		return;
	}

	if (argc >= 2 && argv[1] != NULL && strcmp(argv[1], "bus") == 0) {
		printk("\r\n");
		LCD_BusTest();
		printk("%s", SHELL_PROMPT);
		return;
	}

	if (argc >= 2 && argv[1] != NULL && strcmp(argv[1], "scan") == 0) {
		printk("\r\n");
		LCD_ScanBanks();
		printk("%s", SHELL_PROMPT);
		return;
	}

	if (argc >= 2 && argv[1] != NULL && strcmp(argv[1], "touch") == 0) {
		uint16_t sec = 8;

		if (argc >= 3 && argv[2] != NULL) {
			sec = (uint16_t)atoi(argv[2]);
		}
		printk("\r\n");
		LCD_TouchTest(sec);
		printk("%s", SHELL_PROMPT);
		return;
	}

	if (argc >= 2 && argv[1] != NULL && strcmp(argv[1], "bl") == 0) {
		if (argc >= 3 && argv[2] != NULL && strcmp(argv[2], "inv") == 0) {
			LCD_SetBlActiveLow((uint8_t)(LCD_GetBlActiveLow() ? 0 : 1));
		}
		LCD_Backlight(100);
		printk("backlight 100%%, now %s-active.\r\n",
		       LCD_GetBlActiveLow() ? "LOW" : "HIGH");
		printk("if still dark, try \"lcd bl inv\" (and check VDD/GND on CN6)\r\n");
		printk("%s", SHELL_PROMPT);
		return;
	}

	printk("\r\nLCD ctrl=0x%04X size=%ux%u %s\r\n",
	       (unsigned)LCD_GetCtrl(),
	       (unsigned)LCD_GetWidth(), (unsigned)LCD_GetHeight(),
	       (LCD_GetCtrl() == 0) ? "(NOT initialised)" : "");

	if (LCD_GetWidth() == 0) {
		printk("hint: check the boot log for \"LCD: init failed\"\r\n");
		printk("      run \"lcd diag\" for the FSMC/pin state\r\n");
		printk("%s", SHELL_PROMPT);
		return;
	}

	LCD_TestPattern();
	printk("test pattern: red/green, yellow box in the middle, black \"LCD OK\"\r\n");
	printk("hint: run \"lcd diag\" if the panel stays blank\r\n");
	printk("%s", SHELL_PROMPT);
}

/* album       -> 从本串口收 XMODEM-CRC 的 album.bin，写到 SPI media 数据区
 * album info  -> 读 SPI 相册头，判断数据是否在
 * album test  -> 不读 SPI，用相册同一写屏路径画色块 */
static void demo_album_cmd(void *arg)
{
	char *argv[4] = {0};
	int   argc = cmdline_strtok((char *)arg, argv, 4);
	int n;

	if (argc >= 2 && argv[1] != NULL && strcmp(argv[1], "info") == 0) {
		printk("\r\n");
		lcd_album_info();
		printk("%s", SHELL_PROMPT);
		return;
	}
	if (argc >= 2 && argv[1] != NULL && strcmp(argv[1], "test") == 0) {
		printk("\r\n");
		lcd_album_blit_test();
		printk("%s", SHELL_PROMPT);
		return;
	}

	printk("\r\nalbum: close this terminal, then run:\r\n");
	printk("  python3 tools/serial/album_send.py /dev/ttyUSB0 album.bin\r\n");
	printk("waiting up to 120s for XMODEM...\r\n");
	n = lcd_album_xmodem();
	if (n > 0) {
		printk("album stored %d bytes. run \"album info\" then \"lcd ui\"\r\n", n);
	} else {
		printk("album recv failed\r\n");
	}
	printk("%s", SHELL_PROMPT);
}

/* shell_init_all() 会调这个符号：产品版在 shell_control.c 里定义，
 * demo 不链接那份文件，改由这里只注册演示命令。
 * app/User/app/shell/USART.c 原样复用，它的调用链是：
 *   shell_init_all() -> rx_queue_init / shell_init / shell_input_init
 *                    -> shell_conteol_register()  <-- 落到本函数
 */
/* gif        -> 收 XMODEM 的 gif.bin，写到 SPI media 分区 +6MB
 * 需要先关掉串口终端，和 album 一样 */
static void demo_gif_cmd(void *arg)
{
	int n;

	(void)arg;
	printk("\r\ngif: close this terminal, then run:\r\n");
	printk("  python3 tools/pack/mk_gif.py -o gif.bin --width 160 in.gif\r\n");
	printk("  python3 tools/serial/album_send.py /dev/ttyUSB0 gif.bin\r\n");
	printk("waiting up to 120s for XMODEM...\r\n");

	n = lcd_gif_xmodem();
	if (n > 0) {
		printk("gif stored %d bytes. reboot to play\r\n", n);
	} else {
		printk("gif recv failed\r\n");
	}
	printk("%s", SHELL_PROMPT);
}

void shell_conteol_register(void)
{
	shell_register_command("lcd", demo_lcd_cmd);
	shell_register_command("album", demo_album_cmd);
	shell_register_command("gif", demo_gif_cmd);
	shell_register_command("wifi", demo_wifi_cmd);
	shell_register_command("city", demo_city_cmd);
	shell_register_command("weather", demo_weather_cmd);
}
