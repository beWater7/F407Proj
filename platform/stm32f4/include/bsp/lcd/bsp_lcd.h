#ifndef __BSP_LCD_H__
#define __BSP_LCD_H__

#include "stm32f4xx.h"

/* =====================================================================
 *  野火 4.3" 电容屏（原生 480x800，默认竖屏 480x800，16bit 8080）挂 FSMC
 *
 *  本目录只被 demos/lcd 的 Makefile 显式编译；产品固件（app/）不带屏，
 *  app/Makefile 始终排除 drivers/lcd/。
 *
 *  显示控制器是 OTM8009A，电容触控是 GT911，走软件 I2C，和显示总线分开。
 *
 *  接线（霸天虎 CN6，与野火例程一致）：
 *      CS   = PG10  -> FSMC_NE3      片选，决定 LCD 落在哪个 FSMC 地址窗口
 *      RS   = PF0   -> FSMC_A0       0 = 命令，1 = 数据
 *      WR   = PD5   -> FSMC_NWE
 *      RD   = PD4   -> FSMC_NOE
 *      D0..D15      -> FSMC_D0..D15（PD14 PD15 PD0 PD1 PE7..PE15 PD8 PD9 PD10）
 *      RST  = PF11  普通 GPIO，低有效
 *      BL   = PF9   TIM14_CH1，PWM 调亮度
 *      触控 SCL = PD7    SDA = PD3    RST = PD6    INT = PG8
 *
 *  【关键】D0..D15 / NWE / NOE / A0 这几组线是和 PSRAM 共用同一批 FSMC 引脚，
 *  已由 SRAM_GPIO_Config() 配成 AF12。本驱动只新增 PG10，并顺带把 PF0 重复
 *  配一次（参数与 PSRAM 完全相同，幂等），这样即使初始化顺序被调换，
 *  RS 也不会停在普通 GPIO 状态上。
 *
 *  【调用顺序】LCD_Init() 必须在 FSMC_SRAM_Init() 之后、CPU_TS_TmrInit() 之后。
 * ===================================================================== */

/* ---------------------------------------------------------------------
 * 0. 总开关
 *    本驱动只属于 demos/lcd，产品固件不编译它。
 *    LCD_ENABLE 留作临时整目录屏蔽（设 0 时只是所有函数变成空实现，
 *    仍然参与编译）。
 * --------------------------------------------------------------------- */
#define LCD_ENABLE              1

/* ---------------------------------------------------------------------
 * 1. FSMC 地址窗口 / 片选落在哪个 region
 *
 *    LCD 看成"挂在某个 0x6X000000 上的一块 16 位宽 SRAM"，
 *    往不同偏移写，FSMC 就自动翻转 A0(=RS) 和片选，时序由硬件产生。
 *
 *    片选用哪个 NE 决定了基地址，也决定了 CS 接在哪个 MCU 引脚：
 *      1 = NE1 / PD7  @ 0x60000000
 *      2 = NE2 / PG9  @ 0x64000000
 *      3 = NE3 / PG10 @ 0x68000000   <- 当前默认
 *      4 = NE4 / PG12 @ 0x6C000000   <- 【禁用】被外部 SRAM 占用，
 *                                       而 FreeRTOS 的堆和所有任务栈
 *                                       都在那块 SRAM 里
 *    拿不准就用 shell 的 "lcd scan" 自动试出是哪个，再改回来重编。
 * --------------------------------------------------------------------- */
#define LCD_CS_NE               3

#if   (LCD_CS_NE == 1)
#  define LCD_FSMC_BANK        FSMC_Bank1_NORSRAM1
#  define LCD_BASE             0x60000000UL
#  define LCD_CS_PORT          GPIOD
#  define LCD_CS_PIN           GPIO_Pin_7
#  define LCD_CS_PINSOURCE     GPIO_PinSource7
#  define LCD_CS_CLK           RCC_AHB1Periph_GPIOD
#elif (LCD_CS_NE == 2)
#  define LCD_FSMC_BANK        FSMC_Bank1_NORSRAM2
#  define LCD_BASE             0x64000000UL
#  define LCD_CS_PORT          GPIOG
#  define LCD_CS_PIN           GPIO_Pin_9
#  define LCD_CS_PINSOURCE     GPIO_PinSource9
#  define LCD_CS_CLK           RCC_AHB1Periph_GPIOG
#elif (LCD_CS_NE == 3)
#  define LCD_FSMC_BANK        FSMC_Bank1_NORSRAM3
#  define LCD_BASE             0x68000000UL
#  define LCD_CS_PORT          GPIOG
#  define LCD_CS_PIN           GPIO_Pin_10
#  define LCD_CS_PINSOURCE     GPIO_PinSource10
#  define LCD_CS_CLK           RCC_AHB1Periph_GPIOG
#elif (LCD_CS_NE == 4)
#  define LCD_FSMC_BANK        FSMC_Bank1_NORSRAM4
#  define LCD_BASE             0x6C000000UL
#  define LCD_CS_PORT          GPIOG
#  define LCD_CS_PIN           GPIO_Pin_12
#  define LCD_CS_PINSOURCE     GPIO_PinSource12
#  define LCD_CS_CLK           RCC_AHB1Periph_GPIOG
#else
#  error "LCD_CS_NE must be 1..4"
#endif

/* 扫描时是否把 NE4 也算进去。默认 0：NE4 上挂着 FreeRTOS 的堆，
 * 往那边发命令等于往堆里写数据，可能直接把系统搞崩。 */
#define LCD_SCAN_INCLUDE_NE4    0

/* 16 位数据总线时，FSMC_A0 由 HADDR[1] 驱动（不是 HADDR[0]），
 * 所以"下一格"的字节偏移是 2 而不是 1。 */
#define LCD_REG                 (*(volatile uint16_t *)(LCD_BASE + 0x00))  /* RS=0 */
#define LCD_RAM                 (*(volatile uint16_t *)(LCD_BASE + 0x02))  /* RS=1 */

/* ---------------------------------------------------------------------
 * 2. 板上引脚
 * --------------------------------------------------------------------- */

/* RST = PF11，普通推挽输出，低电平复位 */
#define LCD_RST_PORT            GPIOF
#define LCD_RST_PIN             GPIO_Pin_11
#define LCD_RST_CLK             RCC_AHB1Periph_GPIOF

/* RS = PF0 = FSMC_A0（与 PSRAM 的 A0 共用，配置参数保持一致） */
#define LCD_RS_PORT             GPIOF
#define LCD_RS_PIN              GPIO_Pin_0
#define LCD_RS_PINSOURCE        GPIO_PinSource0
#define LCD_RS_CLK              RCC_AHB1Periph_GPIOF
#define LCD_RS_AF               GPIO_AF_FSMC

/* CS 走 FSMC 复用，引脚由上面的 LCD_CS_NE 推导 */
#define LCD_CS_AF               GPIO_AF_FSMC

/* BL = PF9 = TIM14_CH1 */
#define LCD_BL_PORT             GPIOF
#define LCD_BL_PIN              GPIO_Pin_9
#define LCD_BL_PINSOURCE        GPIO_PinSource9
#define LCD_BL_CLK              RCC_AHB1Periph_GPIOF
#define LCD_BL_AF               GPIO_AF_TIM14
#define LCD_BL_TIM              TIM14
#define LCD_BL_TIM_CLK          RCC_APB1Periph_TIM14
/* 1 = 用 TIM14 PWM 调亮度（默认）；0 = PF9 当普通 GPIO，只做开/关 */
#define LCD_BL_PWM_ENABLE       1
/* 背光极性：野火 F407 霸天虎 的 CN6-27(LCD_BL) 是【低电平点亮】，
 * 而正点原子等模组多为高电平点亮 —— 两者相反。
 * 如果背光该亮的时候全黑、或该灭的时候常亮，翻转这个宏即可。
 * 不用重编也能翻转：串口里执行 `lcd bl inv`。 */
#define LCD_BL_ACTIVE_LOW       0
/* TIM14 挂在 APB1：APB1=42MHz -> 定时器时钟 84MHz。
 * 84 分频 -> 1MHz 计数，周期 1000 -> 1kHz PWM */
#define LCD_BL_PWM_PRESCALER    (84U - 1U)
#define LCD_BL_PWM_PERIOD       (1000U)

/* ---------------------------------------------------------------------
 * 3. 面板参数 / 控制器型号
 *    这块 4.3" 是 OTM8009A + GT911。读 ID 经常是 0，认不出来就按它初始化。
 *    NT35510 / ILI9806 的表还留着，但不是这块屏。
 * --------------------------------------------------------------------- */
#define LCD_CTRL_UNKNOWN        0x0000
#define LCD_CTRL_OTM8009A       0x8009
#define LCD_CTRL_NT35510        0x5510
#define LCD_CTRL_ILI9806        0x9806
#define LCD_CTRL_ILI9486        0x9486
#define LCD_CTRL_NT35310        0x5310
#define LCD_CTRL_ST7796         0x7796
#define LCD_CTRL_ILI9341        0x9341
#define LCD_CTRL_ST7789         0x7789

/* 0 = 自动探测；填上面任一 LCD_CTRL_xxx 可跳过探测、强制指定控制器。
 * （自动探测失败、但屏确实是这个控制器时用） */
#define LCD_PANEL_FORCE         0

/* 1 = 读 ID 失败时仍然按兜底型号（OTM8009A，横屏 800x480）走一遍初始化。
 * 好处有两个：
 *   1) 有些控制器上电后不响应读 ID，必须先初始化才会答 —— 兜底初始化后
 *      驱动会自动再探一次，识别率更高；
 *   2) 就算真认不出来，初始化序列也会被真发出去，"写通路"是否完好
 *      立刻能在屏幕上看见（白屏->黑屏/自检图），不用靠猜。
 * 0 = 读 ID 失败就放弃（只有背光，屏是全白）。 */
#define LCD_FALLBACK_WHEN_ID_FAILS  1

/* 上电自检画面（红绿块 + "LCD OK" + 触控 ID）。
 * 默认 1：裸驱动/产品固件上电就能看见屏是好是坏。
 * LVGL 等自己绘制界面的固件应在 LCD_Init() 之前调 LCD_SetBootSelftest(0)，
 * 否则自检画面会盖住第一帧、或在界面起来前闪一下。 */
#define LCD_BOOT_SELFTEST       1

/* 是否编入 NT35510 的厂家初始化表（约 8.8KB Flash）。
 * 本板是 OTM8009A，留 0；换成 NT35510 屏时改 1 即可恢复支持。 */
#define LCD_ENABLE_NT35510      0

/* MADCTL（寄存器 0x36）里的方向位：
 *   MY=0x80 MX=0x40 MV=0x20 ML=0x10 BGR=0x08 MH=0x04
 * 0x48 = 竖屏 320x480；0x28 = 横屏 480x320（MV|BGR，本驱动默认横屏）。
 * 改了这里，驱动会自动把宽高跟着换过来。 */
#define LCD_MADCTL              0x28

/* 扫描方向（0x3600 参数 = mode << 5）。
 *   bit7 MY = 行地址递减，bit6 MX = 列地址递减，bit5 MV = 行列交换
 *   奇数模式带 MV，是横屏 800x480；偶数模式是竖屏 480x800。
 *
 * 这块 4.3" 模组是竖的（62x124mm），竖屏时画面的"上"才对着人，所以用偶数模式。
 * 竖屏三档：
 *   mode 0 (0x00) MY=0 MX=0  列从左到右、行从上到下  <- 当前默认
 *   mode 2 (0x40) MY=0 MX=1  左右镜像（字会反着写，内容跑到右边）
 *   mode 4 (0x80) MY=1 MX=0  上下颠倒
 * 之前用 2 时整屏左右镜像：字本身没坏，是列地址递减把 x=24 映射到了右边。
 * 改档不用重编：串口执行 "lcd dir N"（0..7）即可试。 */
#define LCD_NT35510_SCAN_MODE   0

/* ---------------------------------------------------------------------
 * 4. 颜色（RGB565）
 * --------------------------------------------------------------------- */
#define LCD_COLOR_WHITE         0xFFFF
#define LCD_COLOR_BLACK         0x0000
#define LCD_COLOR_BLUE          0x001F
#define LCD_COLOR_RED           0xF800
#define LCD_COLOR_GREEN         0x07E0
#define LCD_COLOR_CYAN          0x07FF
#define LCD_COLOR_MAGENTA       0xF81F
#define LCD_COLOR_YELLOW        0xFFE0
#define LCD_COLOR_GRAY          0x8410

#define LCD_RGB565(r, g, b)     (uint16_t)((((r) & 0xF8) << 8) | (((g) & 0xFC) << 3) | ((b) >> 3))

/* ---------------------------------------------------------------------
 * 5. 点阵字库（8x16，ASCII 0x20~0x7E）
 *    实现在 lcd_font_1608.c，整表可替换。
 *    约定：行优先，每字符 16 字节，bit7 = 该行最左像素。
 * --------------------------------------------------------------------- */
#define LCD_FONT_CHARS          95
#define LCD_FONT_W              8
#define LCD_FONT_H              16

extern const uint8_t lcd_font_1608[LCD_FONT_CHARS][LCD_FONT_H];

/* ---------------------------------------------------------------------
 * 6. API
 * --------------------------------------------------------------------- */

/* 初始化：FSMC region3 + 引脚 + 复位 + 读 ID + 灌初始化表。
 * 返回 0 成功，-1 表示 ID 没认出来（此时只有背光的白屏/黑屏，没初始化） */
int      LCD_Init(void);

/* 从内存映射地址直接读写，是最底层的两条通路 */
void     LCD_WriteReg(uint16_t reg, uint16_t val);
uint16_t LCD_ReadReg(uint16_t reg);
uint16_t LCD_ReadID(void);
void     LCD_DumpID(void);              /* 打印 0xD3/0xD4 的原始 ID 字节，用于认生屏 */
void     LCD_Diag(void);                /* 打印 FSMC 寄存器与引脚复用状态，用于排查接线 */
void     LCD_ScanBanks(void);           /* 逐个 FSMC 片选试读 ID，自动找出 LCD 挂在哪个 NE */
void     LCD_BusTest(void);             /* 写 PSRAM 时看屏幕是否也收到，检查片选是否串线 */
void     LCD_SetScanMode(uint8_t mode); /* NT35510 扫描方向 0..7，奇数横屏 800x480 */
uint8_t  LCD_GetScanMode(void);
/* 0 = LCD_Init() 不画自检画面；必须在 LCD_Init() 之前调用 */
void     LCD_SetBootSelftest(uint8_t on);

uint16_t LCD_GetCtrl(void);
uint16_t LCD_GetWidth(void);
uint16_t LCD_GetHeight(void);

void     LCD_SetWindow(uint16_t xs, uint16_t ys, uint16_t xe, uint16_t ye);
void     LCD_DrawPoint(uint16_t x, uint16_t y, uint16_t color);
uint16_t LCD_ReadPoint(uint16_t x, uint16_t y);
void     LCD_Fill(uint16_t xs, uint16_t ys, uint16_t xe, uint16_t ye, uint16_t color);
void     LCD_Clear(uint16_t color);
/* 把 RGB565 小端像素按行写入窗口。count 不足 w*h 时只写已有的像素。 */
void     LCD_Blit(uint16_t xs, uint16_t ys, uint16_t w, uint16_t h,
                  const uint16_t *pix, uint32_t count);
/* 紧跟在 LCD_SetWindow 之后，按已经设好的窗口连续写像素。 */
void     LCD_WritePixels(const uint16_t *pix, uint32_t count);

void     LCD_Backlight(uint8_t percent);   /* 0~100 */
void     LCD_SetBlActiveLow(uint8_t on);   /* 运行时翻转背光极性（0=高电平亮） */
uint8_t  LCD_GetBlActiveLow(void);

/* 文本：scale 为整数放大倍数，字符占 (8*scale) x (16*scale) */
void     LCD_ShowChar(uint16_t x, uint16_t y, char ch,
                      uint16_t fc, uint16_t bc, uint8_t scale);
void     LCD_ShowString(uint16_t x, uint16_t y, const char *str,
                        uint16_t fc, uint16_t bc, uint8_t scale);

/* 出厂自检画面：彩条 + 边框 + 屏幕信息文字，用来一眼确认时序对不对 */
void     LCD_TestPattern(void);

/* 电容触控（GT911 / GT917S）。失败不影响显示。 */
int         LCD_TouchInit(void);                 /* 0 = 芯片有应答 */
int         LCD_TouchOK(void);
const char *LCD_TouchId(void);                   /* 例如 "911"，失败是空串 */
int         LCD_TouchRead(uint16_t *x, uint16_t *y); /* 1 = 当前有按下 */
void        LCD_TouchTest(uint16_t seconds);     /* 轮询并在屏上画点 */

#endif /* __BSP_LCD_H__ */
