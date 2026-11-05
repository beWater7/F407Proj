/**
 * bsp_lcd_touch.c — 野火 4.3" 电容屏上的 GT911 / GT917S
 *
 * 触控和显示不走同一条总线：显示是 FSMC，触控是两根 GPIO 模拟的 I2C。
 * 霸天虎 CN6 上的接法：
 *     SCL = PD7    SDA = PD3    RST = PD6    INT = PG8
 *
 * 芯片有两个 7 位地址，由复位时 INT 的电平决定：
 *     INT 为低 -> 8 位写地址 0xBA（7 位 0x5D），野火例程用这个
 *     INT 为高 -> 8 位写地址 0x28（7 位 0x14）
 * 这里先试 0xBA，不应答再换另一种时序。坐标用轮询，不占 EXTI。
 */

#include "bsp_lcd.h"

#if LCD_ENABLE

#include "core_delay.h"
#include "hal_board.h"
#include "os_debug.h"

#include <string.h>

#define GT9_SCL_PORT            GPIOD
#define GT9_SCL_PIN             GPIO_Pin_7
#define GT9_SDA_PORT            GPIOD
#define GT9_SDA_PIN             GPIO_Pin_3
#define GT9_RST_PORT            GPIOD
#define GT9_RST_PIN             GPIO_Pin_6
#define GT9_INT_PORT            GPIOG
#define GT9_INT_PIN             GPIO_Pin_8

#define GT9_REG_PID             0x8140
#define GT9_REG_STATUS          0x814E
#define GT9_REG_POINT1          0x8150

#define GT9_ADDR_BA             0xBA
#define GT9_ADDR_28             0x28

/* ---- 坐标映射 ----
 * 面板按竖屏 480x800 使用，GT911 原始坐标是横屏方向（x 沿长边、y 沿短边），
 * 所以默认对调 XY。若实机出现上下/左右镜像，改下面两个开关即可：
 *   GT9_MIRROR_X=1  左右翻转
 *   GT9_MIRROR_Y=1  上下翻转
 * 改完用 "lcd touch 8" 验证：点左上角应打印接近 (0,0) 的坐标。 */
#define GT9_SWAP_XY             1
#define GT9_MIRROR_X            1
#define GT9_MIRROR_Y            0
/* 1 = 前 5 次触摸打印原始/映射后的坐标，排查完可改 0 */
#define GT9_DEBUG_RAW           1

static uint8_t  s_ok;
static uint8_t  s_addr;
static char     s_id[8];
static uint8_t  s_dbg_cnt;

static void i2c_delay(void)
{
    CPU_TS_Tmr_Delay_US(5);
}

static void sda_out(void)
{
    GPIO_InitTypeDef gpio;

    gpio.GPIO_Pin   = GT9_SDA_PIN;
    gpio.GPIO_Mode  = GPIO_Mode_OUT;
    gpio.GPIO_OType = GPIO_OType_OD;
    gpio.GPIO_PuPd  = GPIO_PuPd_NOPULL;
    gpio.GPIO_Speed = GPIO_Speed_50MHz;
    GPIO_Init(GT9_SDA_PORT, &gpio);
}

static void sda_in(void)
{
    GPIO_InitTypeDef gpio;

    gpio.GPIO_Pin   = GT9_SDA_PIN;
    gpio.GPIO_Mode  = GPIO_Mode_IN;
    gpio.GPIO_PuPd  = GPIO_PuPd_NOPULL;
    gpio.GPIO_Speed = GPIO_Speed_50MHz;
    gpio.GPIO_OType = GPIO_OType_OD;
    GPIO_Init(GT9_SDA_PORT, &gpio);
}

static void scl_high(void) { GPIO_SetBits(GT9_SCL_PORT, GT9_SCL_PIN); }
static void scl_low(void)  { GPIO_ResetBits(GT9_SCL_PORT, GT9_SCL_PIN); }
static void sda_high(void) { GPIO_SetBits(GT9_SDA_PORT, GT9_SDA_PIN); }
static void sda_low(void)  { GPIO_ResetBits(GT9_SDA_PORT, GT9_SDA_PIN); }
static uint8_t sda_read(void)
{
    return (uint8_t)GPIO_ReadInputDataBit(GT9_SDA_PORT, GT9_SDA_PIN);
}

static void i2c_start(void)
{
    sda_out();
    sda_high();
    scl_high();
    i2c_delay();
    sda_low();
    i2c_delay();
    scl_low();
}

static void i2c_stop(void)
{
    sda_out();
    sda_low();
    i2c_delay();
    scl_high();
    i2c_delay();
    sda_high();
    i2c_delay();
}

static int i2c_write_byte(uint8_t byte)
{
    uint8_t i;
    uint8_t ack;

    sda_out();
    for (i = 0; i < 8U; i++) {
        if ((byte & 0x80U) != 0U) {
            sda_high();
        } else {
            sda_low();
        }
        byte <<= 1;
        i2c_delay();
        scl_high();
        i2c_delay();
        scl_low();
    }
    sda_in();
    i2c_delay();
    scl_high();
    i2c_delay();
    ack = sda_read();
    scl_low();
    return (ack == 0U) ? 0 : -1;
}

static uint8_t i2c_read_byte(uint8_t ack)
{
    uint8_t i;
    uint8_t byte = 0;

    sda_in();
    for (i = 0; i < 8U; i++) {
        byte <<= 1;
        scl_high();
        i2c_delay();
        if (sda_read() != 0U) {
            byte |= 1U;
        }
        scl_low();
        i2c_delay();
    }
    sda_out();
    if (ack) {
        sda_low();
    } else {
        sda_high();
    }
    i2c_delay();
    scl_high();
    i2c_delay();
    scl_low();
    sda_high();
    return byte;
}

static int gt9_write(uint16_t reg, const uint8_t *buf, uint8_t len)
{
    uint8_t i;

    i2c_start();
    if (i2c_write_byte(s_addr) != 0) {
        i2c_stop();
        return -1;
    }
    if (i2c_write_byte((uint8_t)(reg >> 8)) != 0 ||
        i2c_write_byte((uint8_t)(reg & 0xFFU)) != 0) {
        i2c_stop();
        return -1;
    }
    for (i = 0; i < len; i++) {
        if (i2c_write_byte(buf[i]) != 0) {
            i2c_stop();
            return -1;
        }
    }
    i2c_stop();
    return 0;
}

static int gt9_read(uint16_t reg, uint8_t *buf, uint8_t len)
{
    uint8_t i;

    i2c_start();
    if (i2c_write_byte(s_addr) != 0 ||
        i2c_write_byte((uint8_t)(reg >> 8)) != 0 ||
        i2c_write_byte((uint8_t)(reg & 0xFFU)) != 0) {
        i2c_stop();
        return -1;
    }
    i2c_start();
    if (i2c_write_byte((uint8_t)(s_addr | 1U)) != 0) {
        i2c_stop();
        return -1;
    }
    for (i = 0; i < len; i++) {
        buf[i] = i2c_read_byte((uint8_t)(i + 1U < len));
    }
    i2c_stop();
    return 0;
}

static void gt9_gpio_init(void)
{
    GPIO_InitTypeDef gpio;

    RCC_AHB1PeriphClockCmd(RCC_AHB1Periph_GPIOD | RCC_AHB1Periph_GPIOG, ENABLE);

    gpio.GPIO_Mode  = GPIO_Mode_OUT;
    gpio.GPIO_OType = GPIO_OType_OD;
    gpio.GPIO_PuPd  = GPIO_PuPd_NOPULL;
    gpio.GPIO_Speed = GPIO_Speed_50MHz;
    gpio.GPIO_Pin   = GT9_SCL_PIN;
    GPIO_Init(GT9_SCL_PORT, &gpio);
    gpio.GPIO_Pin   = GT9_SDA_PIN;
    GPIO_Init(GT9_SDA_PORT, &gpio);
    scl_high();
    sda_high();

    gpio.GPIO_OType = GPIO_OType_PP;
    gpio.GPIO_PuPd  = GPIO_PuPd_DOWN;
    gpio.GPIO_Pin   = GT9_RST_PIN;
    GPIO_Init(GT9_RST_PORT, &gpio);
    gpio.GPIO_Pin   = GT9_INT_PIN;
    GPIO_Init(GT9_INT_PORT, &gpio);
}

/* int_high=0：复位上升沿期间 INT 保持低，芯片地址变成 0xBA */
static void gt9_reset(uint8_t int_high)
{
    GPIO_InitTypeDef gpio;

    gpio.GPIO_Mode  = GPIO_Mode_OUT;
    gpio.GPIO_OType = GPIO_OType_PP;
    gpio.GPIO_PuPd  = GPIO_PuPd_DOWN;
    gpio.GPIO_Speed = GPIO_Speed_50MHz;
    gpio.GPIO_Pin   = GT9_INT_PIN;
    GPIO_Init(GT9_INT_PORT, &gpio);

    if (int_high) {
        GPIO_SetBits(GT9_INT_PORT, GT9_INT_PIN);
    } else {
        GPIO_ResetBits(GT9_INT_PORT, GT9_INT_PIN);
    }
    GPIO_ResetBits(GT9_RST_PORT, GT9_RST_PIN);
    CPU_TS_Tmr_Delay_MS(10);
    GPIO_SetBits(GT9_RST_PORT, GT9_RST_PIN);
    CPU_TS_Tmr_Delay_MS(10);

    gpio.GPIO_Mode = GPIO_Mode_IN;
    gpio.GPIO_PuPd = GPIO_PuPd_NOPULL;
    gpio.GPIO_Pin  = GT9_INT_PIN;
    GPIO_Init(GT9_INT_PORT, &gpio);
    CPU_TS_Tmr_Delay_MS(50);
}

static int gt9_pid_ok(const uint8_t *pid)
{
    uint8_t i;
    uint8_t n = 0;

    for (i = 0; i < 4U; i++) {
        if (pid[i] >= 0x20U && pid[i] <= 0x7EU) {
            n++;
        }
    }
    return (n >= 3U) ? 1 : 0;
}

static int gt9_try_addr(uint8_t addr, uint8_t int_high)
{
    uint8_t pid[4];
    uint8_t i;

    s_addr = addr;
    gt9_reset(int_high);
    if (gt9_read(GT9_REG_PID, pid, 4) != 0 || !gt9_pid_ok(pid)) {
        return -1;
    }
    for (i = 0; i < 4U && pid[i] >= 0x20U && pid[i] <= 0x7EU; i++) {
        s_id[i] = (char)pid[i];
    }
    s_id[i] = '\0';
    s_ok = 1U;
    return 0;
}

int LCD_TouchInit(void)
{
    s_ok = 0U;
    s_id[0] = '\0';
    gt9_gpio_init();

    if (gt9_try_addr(GT9_ADDR_BA, 0U) == 0 ||
        gt9_try_addr(GT9_ADDR_28, 1U) == 0) {
        return 0;
    }
    return -1;
}

int LCD_TouchOK(void)
{
    return s_ok ? 1 : 0;
}

const char *LCD_TouchId(void)
{
    return s_id;
}

int LCD_TouchRead(uint16_t *x, uint16_t *y)
{
    uint8_t  st;
    uint8_t  pt[4];
    uint8_t  zero = 0;
    uint16_t rx;
    uint16_t ry;
    uint16_t w;
    uint16_t h;

    if (!s_ok || x == NULL || y == NULL) {
        return 0;
    }
    if (gt9_read(GT9_REG_STATUS, &st, 1) != 0) {
        return 0;
    }
    /* bit7 = 缓冲区已更新；低 4 位是触点数。读完必须把状态清掉。 */
    if ((st & 0x80U) == 0U) {
        return 0;
    }
    if ((st & 0x0FU) == 0U) {
        (void)gt9_write(GT9_REG_STATUS, &zero, 1);
        return 0;
    }
    if (gt9_read(GT9_REG_POINT1, pt, 4) != 0) {
        (void)gt9_write(GT9_REG_STATUS, &zero, 1);
        return 0;
    }
    (void)gt9_write(GT9_REG_STATUS, &zero, 1);

    rx = (uint16_t)(pt[0] | ((uint16_t)pt[1] << 8));
    ry = (uint16_t)(pt[2] | ((uint16_t)pt[3] << 8));
    w = LCD_GetWidth();
    h = LCD_GetHeight();

    /* GT911 的坐标轴是"横屏"的：原始 x 沿面板长边(0..799)、y 沿短边(0..479)，
     * 而这块面板现在按竖屏 480x800 使用，所以两个轴必须总是对调：
     *     disp_x = raw_y (0..479)
     *     disp_y = raw_x (0..799)
     *
     * 旧代码只在"某个轴超出屏幕"时才交换，于是屏幕上半部分（raw_x 还没超过
     * 480）不交换，点击整体错位：点顶部返回条会被算成 (44,240)，正好落到
     * 下方按钮上。这就是"上半个屏幕点不准"的原因。 */
#if GT9_SWAP_XY
    {
        uint16_t t = rx;
        rx = ry;
        ry = t;
    }
#endif
#if GT9_MIRROR_X
    if (w != 0U) {
        rx = (uint16_t)(w - 1U - ((rx < w) ? rx : (w - 1U)));
    }
#endif
#if GT9_MIRROR_Y
    if (h != 0U) {
        ry = (uint16_t)(h - 1U - ((ry < h) ? ry : (h - 1U)));
    }
#endif

#if GT9_DEBUG_RAW
    if (s_dbg_cnt < 5U) {
        s_dbg_cnt++;
        os_printf(KERN_WARN "touch raw=(%u,%u) -> disp=(%u,%u) panel=%ux%u\r\n",
                  (unsigned)(pt[0] | ((uint16_t)pt[1] << 8)),
                  (unsigned)(pt[2] | ((uint16_t)pt[3] << 8)),
                  (unsigned)rx, (unsigned)ry, (unsigned)w, (unsigned)h);
    }
#endif

    if (w != 0U && rx >= w) {
        rx = (uint16_t)(w - 1U);
    }
    if (h != 0U && ry >= h) {
        ry = (uint16_t)(h - 1U);
    }
    *x = rx;
    *y = ry;
    return 1;
}

void LCD_TouchTest(uint16_t seconds)
{
    uint16_t i;
    uint16_t n;
    uint16_t x;
    uint16_t y;
    uint16_t w = LCD_GetWidth();
    uint16_t h = LCD_GetHeight();

    if (seconds == 0U) {
        seconds = 8U;
    }
    if (seconds > 30U) {
        seconds = 30U;
    }
    if (!s_ok) {
        os_printf(KERN_WARN "touch: not ready, run after LCD init\r\n");
        return;
    }

    os_printf(KERN_REPORT "touch: id=%s, touch the panel for %u s\r\n",
              s_id, (unsigned)seconds);
    if (w > 8U && h > 24U) {
        LCD_ShowString(4, (uint16_t)(h - 24U), "touch...", LCD_COLOR_YELLOW,
                       LCD_COLOR_BLACK, 1);
    }

    n = (uint16_t)(seconds * 20U);          /* 50ms 一次 */
    for (i = 0; i < n; i++) {
        hal_board_feed_watchdog();
        if (LCD_TouchRead(&x, &y)) {
            uint16_t x1 = x;
            uint16_t y1 = y;

            os_printf(KERN_REPORT "touch: x=%u y=%u\r\n",
                      (unsigned)x, (unsigned)y);
            if (w != 0U && h != 0U) {
                if ((uint16_t)(x1 + 5U) >= w) {
                    x1 = (uint16_t)(w - 6U);
                }
                if ((uint16_t)(y1 + 5U) >= h) {
                    y1 = (uint16_t)(h - 6U);
                }
                LCD_Fill(x1, y1, (uint16_t)(x1 + 5U), (uint16_t)(y1 + 5U),
                         LCD_COLOR_WHITE);
            }
        }
        CPU_TS_Tmr_Delay_MS(50);
    }
    os_printf(KERN_REPORT "touch: done\r\n");
}

#endif /* LCD_ENABLE */
