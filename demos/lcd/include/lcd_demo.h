#ifndef __LCD_DEMO_H__
#define __LCD_DEMO_H__

#include <stdint.h>

/* LCD 演示固件的应用层接口。
 *
 * 只依赖 bsp_lcd（platform 层）和 flash 分区表，不依赖网络 / HTTP / OTA。
 * 产品固件（app/）不编这个目录。 */

/* 相册查看器：全屏直绘 + 触控翻页（由 LVGL 界面的 Album 页进入）。 */
/* 从调试串口收 XMODEM-CRC，写到 media 数据区。返回写入字节数，失败为 -1。 */
int lcd_album_xmodem(void);

/* 串口诊断：读 SPI 相册头 + 抽像素样，判断数据是否在 Flash 里。 */
void lcd_album_info(void);

/* 串口诊断：不读 SPI，用同一条 WritePixels 路径画色块，判断 LCD 写屏是否正常。 */
void lcd_album_blit_test(void);

/* 相册元数据：给 LVGL 界面列图用。count 为 0 表示 media 区没有相册。 */
int lcd_album_count(void);
int lcd_album_get(int idx, uint16_t *w, uint16_t *h);

/* 进相册查看器（全屏直绘 + 触控翻页），返回后调用方负责重画界面。 */
/* 进相册查看器（全屏直绘 + 触控翻页），返回后调用方负责重画界面。 */
void lcd_album_viewer(int start_idx);

/* 从串口收 XMODEM 的 gif.bin，写 SPI media 分区 +6MB。返回字节数。 */
int lcd_gif_xmodem(void);

/* LVGL 主界面：天气 / 相册 / 关于。不返回，直到屏幕退出。 */
void lv_demo_run(void);

#endif
