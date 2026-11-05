/**
 * bsp_lcd.c — 野火 4.3" 电容屏（OTM8009A + GT911，16bit 8080）挂 FSMC
 *
 * 整块屏被当成"挂在 0x68000000 上的 16 位 SRAM"来用：
 *   写 LCD_REG  -> FSMC 自动拉低 RS，屏收到一条命令
 *   写 LCD_RAM  -> FSMC 拉高 RS，屏收到一个参数/像素
 * 时序（地址建立、数据保持、读写周期）全部由 FSMC 硬件产生，CPU 不参与，
 * 所以刷屏速度只取决于总线，不用写任何 NOP 空转。
 *
 * 本目录只被 demos/lcd 编译；产品固件（app/）不带屏，app/Makefile 始终排除它。
 */

#include "bsp_lcd.h"

#if LCD_ENABLE

#include "core_delay.h"     /* CPU_TS_Tmr_Delay_US/MS，顺带带入 typedef.h 的 ARRAY_SIZE */
#include "os_debug.h"

#include <stdarg.h>
#include <stdio.h>          /* vsnprintf，仅用于诊断输出 */

/* =====================================================================
 * 面板与状态
 * ===================================================================== */

typedef struct {
    uint16_t              cmd;
    uint8_t               len;          /* 后面跟几个参数 */
    uint16_t              delay_ms;     /* 发完之后等多久 */
    uint8_t               data[16];
} lcd_init_cmd_t;

typedef struct {
    uint16_t                 id;
    uint16_t                 w_short;   /* 短边（像素） */
    uint16_t                 h_long;    /* 长边（像素） */
    const lcd_init_cmd_t    *seq;
    uint16_t                 seq_len;
    uint8_t                  addr16;    /* 1 = NT35510：命令是 16 位页地址 */
} lcd_panel_t;

static uint16_t s_ctrl   = LCD_CTRL_UNKNOWN;
static uint16_t s_width  = 0;
static uint16_t s_height = 0;
static uint8_t  s_addr16 = 0;
/* 上电自检画面开关，由 LCD_SetBootSelftest() 在 LCD_Init() 之前改 */
static uint8_t  s_boot_selftest = LCD_BOOT_SELFTEST;

/* 原始 ID 字节，认不出屏时原样打印出来给人看 */
#define LCD_ID_DUMP_LEN         8
static uint16_t s_dump_d3[LCD_ID_DUMP_LEN];
static uint16_t s_dump_d4[LCD_ID_DUMP_LEN];

static void lcd_nt35510_restore(void);

/* =====================================================================
 * 1. 最底层：内存映射读写
 * ===================================================================== */

void LCD_WriteReg(uint16_t reg, uint16_t val)
{
    LCD_REG = reg;
    LCD_RAM = val;
}

uint16_t LCD_ReadReg(uint16_t reg)
{
    LCD_REG = reg;
    return LCD_RAM;
}

/* =====================================================================
 * 2. GPIO 与 FSMC 初始化
 * ===================================================================== */

static void lcd_gpio_init(void)
{
    GPIO_InitTypeDef gpio;

    RCC_AHB1PeriphClockCmd(LCD_CS_CLK | LCD_RS_CLK | LCD_RST_CLK | LCD_BL_CLK, ENABLE);

    /* CS / RS 走 FSMC 复用。参数与 SRAM_GPIO_Config() 保持一致（幂等），
     * 这样 LCD 抢在 PSRAM 之前/之后初始化都不会把 RS 留成普通 GPIO。 */
    GPIO_PinAFConfig(LCD_CS_PORT, LCD_CS_PINSOURCE, LCD_CS_AF);
    GPIO_PinAFConfig(LCD_RS_PORT, LCD_RS_PINSOURCE, LCD_RS_AF);

    gpio.GPIO_Mode  = GPIO_Mode_AF;
    gpio.GPIO_Speed = GPIO_Speed_100MHz;
    gpio.GPIO_OType = GPIO_OType_PP;
    gpio.GPIO_PuPd  = GPIO_PuPd_UP;

    gpio.GPIO_Pin = LCD_CS_PIN;
    GPIO_Init(LCD_CS_PORT, &gpio);
    gpio.GPIO_Pin = LCD_RS_PIN;
    GPIO_Init(LCD_RS_PORT, &gpio);

    /* 复位脚先拉住低电平（复位有效） */
    gpio.GPIO_Mode = GPIO_Mode_OUT;
    gpio.GPIO_Pin  = LCD_RST_PIN;
    GPIO_Init(LCD_RST_PORT, &gpio);
    GPIO_ResetBits(LCD_RST_PORT, LCD_RST_PIN);

    /* 背光 */
#if LCD_BL_PWM_ENABLE
    GPIO_PinAFConfig(LCD_BL_PORT, LCD_BL_PINSOURCE, LCD_BL_AF);
    gpio.GPIO_Mode = GPIO_Mode_AF;
    gpio.GPIO_Pin  = LCD_BL_PIN;
    GPIO_Init(LCD_BL_PORT, &gpio);
#else
    gpio.GPIO_Mode = GPIO_Mode_OUT;
    gpio.GPIO_Pin  = LCD_BL_PIN;
    GPIO_Init(LCD_BL_PORT, &gpio);
    GPIO_SetBits(LCD_BL_PORT, LCD_BL_PIN);
#endif
}

/* FSMC 时序值。ADDSET / ADDHLD 是 4 位字段，DATAST 是 8 位 —— 写超了会静默
 * 溢出到相邻字段（StdPeriph 只做按位或，不检查也不减 1），下面用编译期断言钉死。 */
#define LCD_FSMC_WR_ADDSET      4      /*  5 HCLK ≈  30ns */
#define LCD_FSMC_WR_DATAST      40     /* 41 HCLK ≈ 244ns */
#define LCD_FSMC_RD_ADDSET      15     /* 16 HCLK ≈  95ns（字段上限） */
#define LCD_FSMC_RD_DATAST      75     /* 76 HCLK ≈ 452ns → 合计 ≈ 547ns */

_Static_assert(LCD_FSMC_WR_ADDSET <= 15U,  "ADDSET is a 4-bit field (0..15)");
_Static_assert(LCD_FSMC_RD_ADDSET <= 15U,  "ADDSET is a 4-bit field (0..15)");
_Static_assert(LCD_FSMC_WR_DATAST <= 255U, "DATAST is an 8-bit field (0..255)");
_Static_assert(LCD_FSMC_RD_DATAST <= 255U, "DATAST is an 8-bit field (0..255)");

static void lcd_fsmc_config(uint32_t bank)
{
    FSMC_NORSRAMInitTypeDef       init;
    FSMC_NORSRAMTimingInitTypeDef rd;
    FSMC_NORSRAMTimingInitTypeDef wr;

    /* HCLK = 168MHz，1 HCLK ≈ 5.95ns。
     * 一个访问周期 = (ADDSET+1) + (DATAST+1) 个 HCLK。
     *
     *   写：5 + 41 = 46 HCLK ≈ 274ns。
     *   读：16 + 76 = 92 HCLK ≈ 547ns （ILI9486 读周期要求 ≥ 450ns）✓
     *
     * 读比写慢这么多，是因为并口读 GRAM 时屏内部要先把数据准备好搬到总线上，
     * 这个准备时间远大于写。所以必须开扩展模式，读写分开配。
     *
     * 【字段宽度】ADDSET 只有 4 位（0~15），DATAST 是 8 位（0~255），
     * 读周期想再拉长只能加 DATAST。 */
    wr.FSMC_AddressSetupTime      = LCD_FSMC_WR_ADDSET;
    wr.FSMC_AddressHoldTime       = 0;
    wr.FSMC_DataSetupTime         = LCD_FSMC_WR_DATAST;
    wr.FSMC_BusTurnAroundDuration = 0;
    wr.FSMC_CLKDivision           = 0;
    wr.FSMC_DataLatency           = 0;
    wr.FSMC_AccessMode            = FSMC_AccessMode_A;

    rd = wr;
    rd.FSMC_AddressSetupTime = LCD_FSMC_RD_ADDSET;
    rd.FSMC_DataSetupTime    = LCD_FSMC_RD_DATAST;

    init.FSMC_Bank                  = bank;
    init.FSMC_DataAddressMux        = FSMC_DataAddressMux_Disable;
    init.FSMC_MemoryType            = FSMC_MemoryType_SRAM;
    init.FSMC_MemoryDataWidth       = FSMC_MemoryDataWidth_16b;
    init.FSMC_BurstAccessMode       = FSMC_BurstAccessMode_Disable;
    init.FSMC_AsynchronousWait      = FSMC_AsynchronousWait_Disable;
    init.FSMC_WaitSignalPolarity    = FSMC_WaitSignalPolarity_Low;
    init.FSMC_WrapMode              = FSMC_WrapMode_Disable;
    init.FSMC_WaitSignalActive      = FSMC_WaitSignalActive_BeforeWaitState;
    init.FSMC_WriteOperation        = FSMC_WriteOperation_Enable;
    init.FSMC_WaitSignal            = FSMC_WaitSignal_Disable;
    init.FSMC_ExtendedMode          = FSMC_ExtendedMode_Enable;   /* ★ 与 PSRAM 不同 */
    init.FSMC_WriteBurst            = FSMC_WriteBurst_Disable;

    init.FSMC_ReadWriteTimingStruct = &rd;   /* 扩展模式下这里是"读"时序 */
    init.FSMC_WriteTimingStruct     = &wr;   /* 这里是"写"时序 */

    FSMC_NORSRAMInit(&init);
    FSMC_NORSRAMCmd(bank, ENABLE);      /* 别忘使能，否则写进去没反应 */
}

static void lcd_fsmc_init(void)
{
    lcd_fsmc_config(LCD_FSMC_BANK);
}

static void lcd_backlight_init(void)
{
#if LCD_BL_PWM_ENABLE
    TIM_TimeBaseInitTypeDef tb;
    TIM_OCInitTypeDef       oc;

    RCC_APB1PeriphClockCmd(LCD_BL_TIM_CLK, ENABLE);

    /* APB1 = 42MHz，但 APB1 上的定时器时钟翻倍 = 84MHz */
    tb.TIM_Prescaler     = LCD_BL_PWM_PRESCALER;   /* /84 → 1MHz 计数 */
    tb.TIM_CounterMode   = TIM_CounterMode_Up;
    tb.TIM_Period        = LCD_BL_PWM_PERIOD - 1;  /* 1000 → 1kHz */
    tb.TIM_ClockDivision = TIM_CKD_DIV1;
    tb.TIM_RepetitionCounter = 0;
    TIM_TimeBaseInit(LCD_BL_TIM, &tb);

    oc.TIM_OCMode       = TIM_OCMode_PWM1;
    oc.TIM_OutputState  = TIM_OutputState_Enable;
    oc.TIM_OutputNState = TIM_OutputNState_Disable;
    oc.TIM_Pulse        = 0;
    oc.TIM_OCPolarity   = TIM_OCPolarity_High;
    oc.TIM_OCNPolarity  = TIM_OCNPolarity_High;
    oc.TIM_OCIdleState  = TIM_OCIdleState_Reset;
    oc.TIM_OCNIdleState = TIM_OCNIdleState_Reset;
    TIM_OC1Init(LCD_BL_TIM, &oc);
    TIM_OC1PreloadConfig(LCD_BL_TIM, TIM_OCPreload_Enable);
    TIM_ARRPreloadConfig(LCD_BL_TIM, ENABLE);
    TIM_Cmd(LCD_BL_TIM, ENABLE);
#endif
    LCD_Backlight(0);
}

/* 背光极性：0 = 高电平点亮（多数国产 3.5" 模组），1 = 低电平点亮（野火模组）。
 * 做成变量而不是纯宏，是为了让串口 `lcd bl inv` 能当场翻转，不用重编重烧。 */
static uint8_t s_bl_active_low = LCD_BL_ACTIVE_LOW;

void LCD_SetBlActiveLow(uint8_t on)
{
    s_bl_active_low = (on != 0U) ? 1U : 0U;
}

uint8_t LCD_GetBlActiveLow(void)
{
    return s_bl_active_low;
}

void LCD_Backlight(uint8_t percent)
{
    if (percent > 100U) {
        percent = 100U;
    }

    /* 极性只是把"有效"换到另一端：低电平点亮时，亮度 p 对应的是 (100-p) 的高电平占空比 */
    if (s_bl_active_low) {
        percent = (uint8_t)(100U - percent);
    }

#if LCD_BL_PWM_ENABLE
    TIM_SetCompare1(LCD_BL_TIM, (uint32_t)LCD_BL_PWM_PERIOD * percent / 100U);
#else
    if (percent != 0U) {
        GPIO_SetBits(LCD_BL_PORT, LCD_BL_PIN);
    } else {
        GPIO_ResetBits(LCD_BL_PORT, LCD_BL_PIN);
    }
#endif
}

static void lcd_hard_reset(void)
{
    GPIO_ResetBits(LCD_RST_PORT, LCD_RST_PIN);
    CPU_TS_Tmr_Delay_US(20000);         /* 低电平 > 10us */
    GPIO_SetBits(LCD_RST_PORT, LCD_RST_PIN);
    CPU_TS_Tmr_Delay_US(120000);        /* 放开后 > 120ms 才能发命令 */
}

/* =====================================================================
 * 3. 面板识别
 * ===================================================================== */

/* base 是"这块 region 的基地址"：命令口在 +0x00，数据口在 +0x02（16 位总线时
 * FSMC_A0 由 HADDR[1] 驱动）。传参而不是直接用宏，是为了让扫描能试不同片选。 */
static void lcd_read_id_bytes(uint32_t base, uint16_t cmd, uint16_t *out, uint8_t n)
{
    volatile uint16_t *reg = (volatile uint16_t *)(base + 0x00UL);
    volatile uint16_t *ram = (volatile uint16_t *)(base + 0x02UL);
    uint8_t i;

    *reg = cmd;
    for (i = 0; i < n; i++) {
        out[i] = *ram;
    }
}

static int lcd_scan_pair(const uint8_t *buf, uint8_t n, uint8_t hi, uint8_t lo)
{
    uint8_t i;

    for (i = 0; (uint8_t)(i + 1) < n; i++) {
        if (buf[i] == hi && buf[i + 1] == lo) {
            return 1;
        }
    }
    return 0;
}

/*
 * 读 ID 有两个不确定性，这里都用"扫描特征字节对"绕开了：
 *   1) 读回值可能落在 16 位总线的高字节（D15:8），也可能落在低字节（D7:0），
 *      所以低字节序列和高字节序列都要扫一遍；
 *   2) 前面有几个 dummy 字节各家不一，扫相邻字节对就不用关心偏移。
 */
static uint16_t lcd_probe_panel(uint32_t base)
{
    static const struct {
        uint8_t  hi;
        uint8_t  lo;
        uint16_t id;
    } sig[] = {
        { 0x98, 0x06, LCD_CTRL_ILI9806 },
        { 0x94, 0x86, LCD_CTRL_ILI9486 },
        { 0x53, 0x10, LCD_CTRL_NT35310 },
        { 0x77, 0x96, LCD_CTRL_ST7796  },
        { 0x93, 0x41, LCD_CTRL_ILI9341 },
        { 0x77, 0x89, LCD_CTRL_ST7789  },
    };

    uint8_t lo[LCD_ID_DUMP_LEN];
    uint8_t hi[LCD_ID_DUMP_LEN];
    uint8_t i;
    uint8_t k;
    uint8_t pass;

    (void)*(volatile uint16_t *)(base + 0x02UL);   /* 第一次读往往是垃圾，丢掉 */

    for (pass = 0; pass < 2U; pass++) {
        uint16_t *raw = (pass == 0U) ? s_dump_d3 : s_dump_d4;

        lcd_read_id_bytes(base, (pass == 0U) ? 0xD3U : 0xD4U, raw, LCD_ID_DUMP_LEN);
        for (i = 0; i < LCD_ID_DUMP_LEN; i++) {
            lo[i] = (uint8_t)(raw[i] & 0xFFU);
            hi[i] = (uint8_t)(raw[i] >> 8);
        }
        for (k = 0; k < ARRAY_SIZE(sig); k++) {
            if (lcd_scan_pair(lo, LCD_ID_DUMP_LEN, sig[k].hi, sig[k].lo) ||
                lcd_scan_pair(hi, LCD_ID_DUMP_LEN, sig[k].hi, sig[k].lo)) {
                return sig[k].id;
            }
        }
    }
    return LCD_CTRL_UNKNOWN;
}

/* NT35510 的 ID 不在 0xD3 里。要先打开厂家页，再读 0xC500/0xC501，
 * 正常应得到 0x55、0x10。回读可能落在 16 位总线的高字节或低字节。 */
static void lcd_bus_write(uint32_t base, uint16_t cmd, uint16_t data, uint8_t has_data)
{
    volatile uint16_t *reg = (volatile uint16_t *)(base + 0x00UL);
    volatile uint16_t *ram = (volatile uint16_t *)(base + 0x02UL);

    *reg = cmd;
    if (has_data) {
        *ram = data;
    }
}

static uint16_t lcd_bus_read(uint32_t base, uint16_t cmd)
{
    volatile uint16_t *reg = (volatile uint16_t *)(base + 0x00UL);
    volatile uint16_t *ram = (volatile uint16_t *)(base + 0x02UL);

    *reg = cmd;
    return *ram;
}

static int lcd_byte_is(uint16_t raw, uint8_t expect)
{
    return ((raw & 0xFFU) == expect) || ((uint8_t)(raw >> 8) == expect);
}

static uint16_t lcd_probe_nt35510(uint32_t base)
{
    static const uint16_t unlock[][2] = {
        { 0xF000, 0x55 }, { 0xF001, 0xAA }, { 0xF002, 0x52 },
        { 0xF003, 0x08 }, { 0xF004, 0x01 },
    };
    uint8_t  i;
    uint16_t hi;
    uint16_t lo;

    for (i = 0; i < ARRAY_SIZE(unlock); i++) {
        lcd_bus_write(base, unlock[i][0], unlock[i][1], 1U);
    }
    hi = lcd_bus_read(base, 0xC500);
    lo = lcd_bus_read(base, 0xC501);
    if (lcd_byte_is(hi, 0x55) && lcd_byte_is(lo, 0x10)) {
        return LCD_CTRL_NT35510;
    }
    return LCD_CTRL_UNKNOWN;
}

static uint16_t lcd_probe_all(uint32_t base)
{
    uint16_t id = lcd_probe_panel(base);

    if (id == LCD_CTRL_UNKNOWN) {
        id = lcd_probe_nt35510(base);
    }
    return id;
}

/* ---- 片选扫描：LCD 到底挂在哪个 NE 上？ ---- */

/*
 * 读回全 FF 最常见的原因不是时序，而是"屏压根没被选中"：
 * 代码在 region3 发命令，可屏的片选实际接在 NE1/NE2 上，
 * 屏不动作 → 数据线没人驱动 → 读回全 1。
 *
 * 这里把候选 NE 挨个配一遍（同一套时序），发 0xD3/0xD4 看哪个有人应答。
 *
 * 【危险】NE4 = 0x6C000000 上是外部 SRAM，FreeRTOS 的堆和所有任务栈都住在
 * 那里；往那边发命令等于往堆里写数据。所以默认不扫它（LCD_SCAN_INCLUDE_NE4）。
 */
typedef struct {
    uint32_t      bank;
    uint32_t      base;
    GPIO_TypeDef *port;
    uint16_t      pin;
    uint8_t       src;
    uint32_t      clk;
    const char   *name;
} lcd_cs_cand_t;

static const lcd_cs_cand_t s_cs_cand[] = {
    { FSMC_Bank1_NORSRAM1, 0x60000000UL, GPIOD, GPIO_Pin_7,  GPIO_PinSource7,  RCC_AHB1Periph_GPIOD, "NE1/PD7 " },
#if !defined(CONFIG_APP_DHT11)
    { FSMC_Bank1_NORSRAM2, 0x64000000UL, GPIOG, GPIO_Pin_9,  GPIO_PinSource9,  RCC_AHB1Periph_GPIOG, "NE2/PG9 " },
#endif
    { FSMC_Bank1_NORSRAM3, 0x68000000UL, GPIOG, GPIO_Pin_10, GPIO_PinSource10, RCC_AHB1Periph_GPIOG, "NE3/PG10" },
#if LCD_SCAN_INCLUDE_NE4
    { FSMC_Bank1_NORSRAM4, 0x6C000000UL, GPIOG, GPIO_Pin_12, GPIO_PinSource12, RCC_AHB1Periph_GPIOG, "NE4/PG12" },
#endif
};

static void lcd_cs_gpio_config(const lcd_cs_cand_t *c)
{
    GPIO_InitTypeDef gpio;

    RCC_AHB1PeriphClockCmd(c->clk, ENABLE);
    GPIO_PinAFConfig(c->port, c->src, GPIO_AF_FSMC);

    gpio.GPIO_Mode  = GPIO_Mode_AF;
    gpio.GPIO_OType = GPIO_OType_PP;
    gpio.GPIO_Speed = GPIO_Speed_100MHz;
    gpio.GPIO_PuPd  = GPIO_PuPd_UP;
    gpio.GPIO_Pin   = c->pin;
    GPIO_Init(c->port, &gpio);
}

/* 把一根引脚放回高阻输入：扫描借用了别人的片选脚，扫完必须还给人家 */
static void lcd_pin_to_input(GPIO_TypeDef *port, uint16_t pin)
{
    GPIO_InitTypeDef gpio;

    gpio.GPIO_Mode  = GPIO_Mode_IN;
    gpio.GPIO_PuPd  = GPIO_PuPd_NOPULL;
    gpio.GPIO_Pin   = pin;
    GPIO_Init(port, &gpio);
}

void LCD_ScanBanks(void)
{
    uint8_t i;

    os_printf(KERN_WARN "LCD scan: trying each FSMC chip select\r\n");

    for (i = 0; i < ARRAY_SIZE(s_cs_cand); i++) {
        const lcd_cs_cand_t *c = &s_cs_cand[i];
        uint16_t id;

        lcd_cs_gpio_config(c);
        lcd_fsmc_config(c->bank);

        id = lcd_probe_all(c->base);

        /* 打印原始回读字节（不能只打印 id：没认出来时 id 就是哨兵 0，等于没说） */
        os_printf(KERN_WARN "LCD scan: %s -> %s (0x%04X) raw=%04X %04X %04X %04X\r\n",
                  c->name,
                  (id != LCD_CTRL_UNKNOWN) ? "ANSWERED" : "no answer",
                  (unsigned)id,
                  (unsigned)s_dump_d3[0], (unsigned)s_dump_d3[1],
                  (unsigned)s_dump_d3[2], (unsigned)s_dump_d3[3]);

        if (id != LCD_CTRL_UNKNOWN) {
            os_printf(KERN_WARN "LCD scan: ANSWERED here -> set LCD_CS_NE in bsp_lcd.h\r\n");
        }
    }

    /*
     * 关键：扫描是"借"别人的片选来试，扫完必须把状态还原。
     *
     * 这里曾经漏了还原，把 LCD 自己所在的 bank 留在了 DISABLE 状态，
     * 后面的初始化序列和显存写入全落在一个被禁用的 bank 上，
     * 紧接着的下一次读地址就触发了 HardFault（PC 正落在 lcd_probe_panel 的
     * 第一条 ldrh 上，R0=LCD_BASE）。
     */
    for (i = 0; i < ARRAY_SIZE(s_cs_cand); i++) {
        const lcd_cs_cand_t *c = &s_cs_cand[i];

        if (c->bank == LCD_FSMC_BANK) {
            lcd_cs_gpio_config(c);              /* LCD 自己的 CS 装回去 */
        } else {
            FSMC_NORSRAMCmd(c->bank, DISABLE);  /* 借来的 bank 关掉 */
            lcd_pin_to_input(c->port, c->pin);  /* 引脚还给别人 */
        }
    }
    lcd_fsmc_init();                            /* LCD 自己的 bank 重新使能 */
    if (s_addr16) {
        lcd_nt35510_restore();
    }
    os_printf(KERN_WARN "LCD scan: done, LCD bank restored\r\n");
}

/* ---- 诊断输出：尽量用最少的 os_printf 调用拼出整齐的整行 ---- */

static void lcd_fmt_append(char *buf, size_t cap, size_t *used, const char *fmt, ...)
{
    va_list ap;
    int     n;

    if (*used >= cap) {
        return;
    }
    va_start(ap, fmt);
    n = vsnprintf(buf + *used, cap - *used, fmt, ap);
    va_end(ap);
    if (n > 0) {
        *used += (size_t)n;
        if (*used >= cap) {
            *used = cap - 1U;
        }
    }
}

/* 检查一个引脚有没有被软件配成预期的样子 */
#define LCD_PIN_AS_OUTPUT       0xFFU

static void lcd_pin_status(char *buf, size_t cap, size_t *used,
                           const char *name, GPIO_TypeDef *port,
                           uint8_t pin, uint8_t want_af)
{
    uint32_t moder = (port->MODER >> (pin * 2U)) & 0x3U;
    uint32_t afr   = (pin < 8U)
                   ? ((port->AFR[0] >> (pin * 4U)) & 0xFU)
                   : ((port->AFR[1] >> ((pin - 8U) * 4U)) & 0xFU);

    if (want_af == LCD_PIN_AS_OUTPUT) {
        lcd_fmt_append(buf, cap, used, " %s=m%lu%s", name, (unsigned long)moder,
                       (moder == 1U) ? "OK" : "BAD");
    } else {
        lcd_fmt_append(buf, cap, used, " %s=af%lu%s", name, (unsigned long)afr,
                       ((moder == 2U) && (afr == want_af)) ? "OK" : "BAD");
    }
}

void LCD_DumpID(void)
{
    char   line[200];
    size_t used;
    uint8_t i;

    used = 0;
    for (i = 0; i < LCD_ID_DUMP_LEN; i++) {
        lcd_fmt_append(line, sizeof(line), &used, " %02X/%02X",
                       (unsigned)(s_dump_d3[i] & 0xFFU),
                       (unsigned)(s_dump_d3[i] >> 8));
    }
    lcd_fmt_append(line, sizeof(line), &used, "  (低字节/高字节)");
    os_printf(KERN_WARN "LCD: RD 0xD3 ->%s\r\n", line);

    used = 0;
    for (i = 0; i < LCD_ID_DUMP_LEN; i++) {
        lcd_fmt_append(line, sizeof(line), &used, " %02X/%02X",
                       (unsigned)(s_dump_d4[i] & 0xFFU),
                       (unsigned)(s_dump_d4[i] >> 8));
    }
    os_printf(KERN_WARN "LCD: RD 0xD4 ->%s\r\n", line);
}

/*
 * 把"软件到底配成什么样了"打出来，用来把软件因素和接线因素分开。
 * 只要这里全是 OK，就说明寄存器/引脚都按预期写进去了，问题在板上走线。
 */
void LCD_Diag(void)
{
    char     line[200];
    size_t   used;
    uint32_t bcr  = FSMC_Bank1->BTCR[LCD_FSMC_BANK];
    uint32_t btr  = FSMC_Bank1->BTCR[LCD_FSMC_BANK + 1U];
    uint32_t bwtr = FSMC_Bank1E->BWTR[LCD_FSMC_BANK];

    os_printf(KERN_WARN "LCD diag: BCR3=%08lX BTR3=%08lX BWTR3=%08lX\r\n",
              (unsigned long)bcr, (unsigned long)btr, (unsigned long)bwtr);
    /* MBKEN(bit0) 必须为 1，否则整个 region 没使能，读写都是空气 */
    os_printf(KERN_WARN "LCD diag: MBKEN=%lu(want 1) "
              "wr[ADDSET=%lu DATAST=%lu] rd[ADDSET=%lu DATAST=%lu]\r\n",
              (unsigned long)(bcr & 1U),
              (unsigned long)(bwtr & 0xFU), (unsigned long)((bwtr >> 8) & 0xFFU),
              (unsigned long)(btr & 0xFU),  (unsigned long)((btr >> 8) & 0xFFU));

    used = 0;
    lcd_pin_status(line, sizeof(line), &used, "CS/PG10",  GPIOG, 10, 12U);
    lcd_pin_status(line, sizeof(line), &used, "RS/PF0",   GPIOF,  0, 12U);
    lcd_pin_status(line, sizeof(line), &used, "WR/PD5",   GPIOD,  5, 12U);
    lcd_pin_status(line, sizeof(line), &used, "RD/PD4",   GPIOD,  4, 12U);
    lcd_pin_status(line, sizeof(line), &used, "D0/PD14",  GPIOD, 14, 12U);
    lcd_pin_status(line, sizeof(line), &used, "D4/PE7",   GPIOE,  7, 12U);
    lcd_pin_status(line, sizeof(line), &used, "D13/PD8",  GPIOD,  8, 12U);
    lcd_pin_status(line, sizeof(line), &used, "D15/PD10", GPIOD, 10, 12U);
    os_printf(KERN_WARN "LCD diag:%s\r\n", line);

    used = 0;
    lcd_pin_status(line, sizeof(line), &used, "RST/PF11", GPIOF, 11, LCD_PIN_AS_OUTPUT);
#if LCD_BL_PWM_ENABLE
    lcd_pin_status(line, sizeof(line), &used, "BL/PF9",   GPIOF,  9, 9U);
#else
    lcd_pin_status(line, sizeof(line), &used, "BL/PF9",   GPIOF,  9, LCD_PIN_AS_OUTPUT);
#endif
    /* RST 复位后必须回到高电平；如果这里是 0，屏一直被按在复位里 */
    lcd_fmt_append(line, sizeof(line), &used, " RST=%lu(want 1) BL=%lu",
                   (unsigned long)GPIO_ReadOutputDataBit(LCD_RST_PORT, LCD_RST_PIN),
                   (unsigned long)TIM_GetCapture1(LCD_BL_TIM));
    os_printf(KERN_WARN "LCD diag:%s\r\n", line);
}

/* =====================================================================
 * 4. 面板初始化序列
 * ===================================================================== */

/*
 * ILI9486 / NT35310 / ST7796 共用的一套初始化，16bit RGB565。
 * 这三个控制器的寄存器定义高度重合（NT35310 本来就是照着 ILI9486 做的），
 * 正点原子 3.5" 屏的两个版本也是同一套流程。
 *
 * 如果某块屏亮起来但颜色不对：先查 0x3A 是不是 0x55（16bit），
 * 再查 0x36 的 BGR 位（LCD_MADCTL）；方向不对就只改 LCD_MADCTL。
 */
static const lcd_init_cmd_t s_seq_320x480[] = {
    { 0xF1,  1,  0, { 0x36 } },
    { 0xF2,  1,  0, { 0x18 } },
    { 0xF8,  1,  0, { 0x27 } },
    { 0xF9,  1,  0, { 0x63 } },
    { 0xFC,  1,  0, { 0x06 } },
    { 0xC0,  1,  0, { 0x0F } },     /* Power Control 1 */
    { 0xC1,  1,  0, { 0x10 } },     /* Power Control 2 */
    { 0xC2,  1,  0, { 0x10 } },     /* Power Control 3 */
    { 0xC5,  4,  0, { 0x1E, 0x28, 0x28, 0x0A } },   /* VCOM */
    { 0xB4,  1,  0, { 0x02 } },     /* Display Inversion Control */
    { 0xB6,  3,  0, { 0x02, 0x22, 0x22 } },        /* Display Function */
    { 0xE0, 15,  0, { 0x0F, 0x11, 0x16, 0x0E, 0x0D, 0x1E, 0x0D, 0x0D,
                      0x0E, 0x2A, 0x2B, 0x0B, 0x2C, 0x25, 0x0D } }, /* 正极性 Gamma */
    { 0xE1, 15,  0, { 0x01, 0x1F, 0x22, 0x0E, 0x0B, 0x02, 0x0B, 0x0B,
                      0x0B, 0x1E, 0x1F, 0x0E, 0x2F, 0x28, 0x0F } }, /* 负极性 Gamma */
    { 0x36,  1,  0, { LCD_MADCTL } },              /* 方向 */
    { 0x3A,  1,  0, { 0x55 } },                    /* COLMOD：16bit/像素 */
    { 0x11,  0, 120, { 0 } },                      /* Sleep Out，必须等 120ms */
    { 0x29,  0,  20, { 0 } },                      /* Display On */
};

/* ILI9806G 的完整 gamma 很长。这里只做“打开显示”的最短序列，
 * 用来确认这颗芯片在总线上。画面偏暗或偏色时再补厂家 gamma。 */
static const lcd_init_cmd_t s_seq_ili9806[] = {
    { 0xFF, 3, 0, { 0xFF, 0x98, 0x06 } },          /* 打开 EXTC */
    { 0xBA, 1, 0, { 0x60 } },
    { 0x3A, 1, 0, { 0x55 } },                      /* RGB565 */
    { 0x36, 1, 0, { LCD_MADCTL } },
    { 0x11, 0, 120, { 0 } },
    { 0x29, 0,  20, { 0 } },
};

#if LCD_ENABLE_NT35510
#include "lcd_nt35510_seq.inc"
#endif

/* 野火霸天虎 4.3" OTM8009A 厂家初始化表。命令格式和窗口地址与例程一致。 */
#include "lcd_otm8009a_seq.inc"

static const lcd_panel_t s_panels[] = {
#if LCD_ENABLE_NT35510
    { LCD_CTRL_NT35510, 480, 800, s_seq_nt35510, ARRAY_SIZE(s_seq_nt35510), 1 },
#endif
    { LCD_CTRL_OTM8009A, 480, 800, s_seq_otm8009a, ARRAY_SIZE(s_seq_otm8009a), 1 },
    { LCD_CTRL_ILI9806, 480, 800, s_seq_ili9806, ARRAY_SIZE(s_seq_ili9806), 0 },
    { LCD_CTRL_ILI9486, 320, 480, s_seq_320x480, ARRAY_SIZE(s_seq_320x480), 0 },
    { LCD_CTRL_NT35310, 320, 480, s_seq_320x480, ARRAY_SIZE(s_seq_320x480), 0 },
    { LCD_CTRL_ST7796,  320, 480, s_seq_320x480, ARRAY_SIZE(s_seq_320x480), 0 },
};

static const lcd_panel_t *lcd_find_panel(uint16_t id)
{
    uint8_t i;

    for (i = 0; i < ARRAY_SIZE(s_panels); i++) {
        if (s_panels[i].id == id) {
            return &s_panels[i];
        }
    }
    return NULL;
}

static void lcd_run_seq(const lcd_init_cmd_t *seq, uint16_t n)
{
    uint16_t i;
    uint8_t  j;

    for (i = 0; i < n; i++) {
        LCD_REG = seq[i].cmd;
        for (j = 0; j < seq[i].len; j++) {
            LCD_RAM = seq[i].data[j];
        }
        if (seq[i].delay_ms != 0U) {
            CPU_TS_Tmr_Delay_MS(seq[i].delay_ms);
        }
    }
}

/* =====================================================================
 * 5. 初始化入口
 * ===================================================================== */

static void lcd_set_geometry(const lcd_panel_t *panel)
{
#if ((LCD_MADCTL & 0x20U) != 0U)
    /* MV 位置起来 = X/Y 互换，所以横屏时宽取长边 */
    s_width  = panel->h_long;
    s_height = panel->w_short;
#else
    s_width  = panel->w_short;
    s_height = panel->h_long;
#endif
}

/* 0x3600 的参数是 MADCTL：bit7 MY、bit6 MX、bit5 MV。
 * MV 置位（奇数档）是横屏 800x480，不置位（偶数档）是竖屏 480x800。
 * 具体档位含义见 bsp_lcd.h 里 LCD_NT35510_SCAN_MODE 的注释。 */
static uint8_t s_scan_mode = LCD_NT35510_SCAN_MODE;

static void lcd_nt35510_scan(uint8_t mode)
{
    if (mode > 7U) {
        mode = LCD_NT35510_SCAN_MODE;
    }
    s_scan_mode = mode;
    if ((mode & 1U) == 0U) {
        s_width  = 480;
        s_height = 800;
    } else {
        s_width  = 800;
        s_height = 480;
    }
    LCD_REG = 0x3600;
    LCD_RAM = (uint16_t)(mode << 5);
}

/*
 * 读 NT35510 的 ID 要先写 0xF000..0xF004 打开厂家命令区（CMD2）第 1 页。
 * 探测完不关掉，控制器就一直停在那一页，之后的扫描方向设置可能不生效。
 * 55 AA 52 08 00 = 厂家命令区第 0 页（和初始化表末尾一致）。
 * 第 4 个字节必须是 0x08，写成 0x00 时 0x2A/0x2B 窗口不生效，
 * 后面的像素都堆在默认窗口开头，屏幕上只剩一小块。
 */
static void lcd_nt35510_restore(void)
{
    static const uint16_t leave[][2] = {
        { 0xF000, 0x55 }, { 0xF001, 0xAA }, { 0xF002, 0x52 },
        { 0xF003, 0x08 }, { 0xF004, 0x00 },
    };
    uint8_t i;

    for (i = 0; i < ARRAY_SIZE(leave); i++) {
        LCD_REG = leave[i][0];
        LCD_RAM = leave[i][1];
    }
    lcd_nt35510_scan(s_scan_mode);
    LCD_REG = 0x3A00;
    LCD_RAM = 0x55;
}

void LCD_SetScanMode(uint8_t mode)
{
    if (!s_addr16) {
        os_printf(KERN_WARN "lcd dir: this panel has no 0x3600 scan mode\r\n");
        return;
    }
    s_scan_mode = (mode > 7U) ? LCD_NT35510_SCAN_MODE : mode;
    /* NT35510 改方向前要先回到用户页。OTM8009A 没有那套口令，直接写 0x3600。 */
    if (s_ctrl == LCD_CTRL_NT35510) {
        lcd_nt35510_restore();
    } else {
        lcd_nt35510_scan(s_scan_mode);
    }
    os_printf(KERN_REPORT "lcd dir: mode %u (0x3600=0x%02X) -> %ux%u\r\n",
              (unsigned)s_scan_mode, (unsigned)(s_scan_mode << 5),
              (unsigned)s_width, (unsigned)s_height);
}

uint8_t LCD_GetScanMode(void)
{
    return s_scan_mode;
}

static void lcd_apply_panel(const lcd_panel_t *panel)
{
    s_addr16 = panel->addr16;
    s_ctrl   = panel->id;
    lcd_run_seq(panel->seq, panel->seq_len);
    if (panel->addr16) {
        lcd_nt35510_scan(s_scan_mode);
    } else {
        lcd_set_geometry(panel);
    }
    LCD_Clear(LCD_COLOR_BLACK);
}

int LCD_Init(void)
{
    const lcd_panel_t *panel;
    uint16_t            id;
    uint8_t             forced   = (LCD_PANEL_FORCE != 0) ? 1U : 0U;
    uint8_t             fallback = 0U;
    const char         *mode;

    lcd_gpio_init();
    lcd_fsmc_init();
    lcd_backlight_init();

    lcd_hard_reset();
    LCD_Backlight(100);                 /* 先亮背光：白屏说明供电和背光没问题 */

    if (forced) {
        id = (uint16_t)LCD_PANEL_FORCE;
    } else {
        id = lcd_probe_all(LCD_BASE);
    }
    panel = lcd_find_panel(id);

    if (panel == NULL) {
        LCD_DumpID();
        LCD_Diag();
        /* 没认出屏时，先把"片选到底接在哪个 NE"这件事自动排掉 */
        LCD_ScanBanks();
#if LCD_FALLBACK_WHEN_ID_FAILS
        panel    = &s_panels[0];        /* 兜底：OTM8009A，横屏 800x480 */
        fallback = 1U;
#else
        os_printf(KERN_WARN "LCD: panel not recognised (id=0x%04X).\r\n",
                  (unsigned)id);
        return -1;
#endif
    }

    /* 唯一一处真正下发初始化序列的地方 */
    lcd_apply_panel(panel);

#if LCD_FALLBACK_WHEN_ID_FAILS
    if (fallback && s_ctrl != LCD_CTRL_OTM8009A) {
        /* 有些控制器上电后不响应读 ID，必须先收到初始化序列才肯答。
         * OTM8009A 不走这里：第二次探测会写 NT35510 的 55 AA 52，
         * 那套口令会把列窗口关掉。 */
        id = lcd_probe_all(LCD_BASE);
        {
            const lcd_panel_t *p2 = lcd_find_panel(id);

            if (p2 != NULL) {
                fallback = 0U;
                os_printf(KERN_WARN "LCD: ID readable after init -> 0x%04X\r\n",
                          (unsigned)id);
                if (p2 != panel) {
                    panel = p2;
                    lcd_apply_panel(panel);
                }
            } else {
                os_printf(KERN_WARN "LCD: ID still unreadable (last=0x%04X), "
                          "running as 0x%04X.\r\n",
                          (unsigned)id, (unsigned)s_ctrl);
            }
        }
        if (s_ctrl == LCD_CTRL_NT35510) {
            lcd_nt35510_restore();
        }
    } else if (fallback) {
        os_printf(KERN_WARN "LCD: ID unreadable, running as OTM8009A 800x480.\r\n");
    }
#endif

    mode = fallback ? "fallback" : (forced ? "forced" : "auto");
    os_printf(KERN_REPORT "LCD: ctrl=0x%04X %ux%u %s OK\r\n",
              (unsigned)s_ctrl, (unsigned)s_width, (unsigned)s_height, mode);

    /* 触控失败不影响显示。自检画面默认画，LVGL 类固件会先关掉它。 */
    if (LCD_TouchInit() == 0) {
        os_printf(KERN_REPORT "LCD: touch %s OK\r\n", LCD_TouchId());
    } else {
        os_printf(KERN_WARN "LCD: touch no answer (SCL=PD7 SDA=PD3 RST=PD6 INT=PG8)\r\n");
    }
    if (s_boot_selftest) {
        LCD_TestPattern();
        if (LCD_TouchOK()) {
            LCD_ShowString(4, (uint16_t)(s_height - LCD_FONT_H - 4U),
                           LCD_TouchId(), LCD_COLOR_CYAN, LCD_COLOR_BLACK, 1);
        }
    } else {
        LCD_Clear(LCD_COLOR_BLACK);
    }
    return 0;
}

void LCD_SetBootSelftest(uint8_t on)
{
    s_boot_selftest = on ? 1U : 0U;
}

uint16_t LCD_GetCtrl(void)   { return s_ctrl;   }
uint16_t LCD_GetWidth(void)  { return s_width;  }
uint16_t LCD_GetHeight(void) { return s_height; }

/* =====================================================================
 * 6. 绘图
 * ===================================================================== */

void LCD_SetWindow(uint16_t xs, uint16_t ys, uint16_t xe, uint16_t ye)
{
    if (s_addr16) {
        /* NT35510 刚写完像素会丢掉紧接着的第一条命令，列地址因此失效。
         * 先发一条空命令把这次丢弃耗掉。
         * OTM8009A 例程开窗口前不发这条。0x0000 在厂家命令打开时是地址偏移。 */
        if (s_ctrl != LCD_CTRL_OTM8009A) {
            LCD_REG = 0x0000;
        }

        LCD_REG = 0x2A00; LCD_RAM = (uint16_t)(xs >> 8);
        LCD_REG = 0x2A01; LCD_RAM = (uint16_t)(xs & 0xFFU);
        LCD_REG = 0x2A02; LCD_RAM = (uint16_t)(xe >> 8);
        LCD_REG = 0x2A03; LCD_RAM = (uint16_t)(xe & 0xFFU);

        LCD_REG = 0x2B00; LCD_RAM = (uint16_t)(ys >> 8);
        LCD_REG = 0x2B01; LCD_RAM = (uint16_t)(ys & 0xFFU);
        LCD_REG = 0x2B02; LCD_RAM = (uint16_t)(ye >> 8);
        LCD_REG = 0x2B03; LCD_RAM = (uint16_t)(ye & 0xFFU);

        LCD_REG = 0x2C00;
        return;
    }

    LCD_REG = 0x2A;                 /* 列地址 */
    LCD_RAM = (uint16_t)(xs >> 8);
    LCD_RAM = (uint16_t)(xs & 0xFFU);
    LCD_RAM = (uint16_t)(xe >> 8);
    LCD_RAM = (uint16_t)(xe & 0xFFU);

    LCD_REG = 0x2B;                 /* 行地址 */
    LCD_RAM = (uint16_t)(ys >> 8);
    LCD_RAM = (uint16_t)(ys & 0xFFU);
    LCD_RAM = (uint16_t)(ye >> 8);
    LCD_RAM = (uint16_t)(ye & 0xFFU);

    /* 只发命令不跟参数：之后每个 LCD_RAM 写都是一个像素，
     * 由屏自己按窗口自增地址，我们不用管换行 */
    LCD_REG = 0x2C;                 /* 写 GRAM */
}

void LCD_DrawPoint(uint16_t x, uint16_t y, uint16_t color)
{
    if (x >= s_width || y >= s_height) {
        return;
    }
    LCD_SetWindow(x, y, x, y);
    LCD_RAM = color;
}

uint16_t LCD_ReadPoint(uint16_t x, uint16_t y)
{
    if (x >= s_width || y >= s_height) {
        return 0;
    }
    LCD_SetWindow(x, y, x, y);
    LCD_REG = s_addr16 ? 0x2E00 : 0x2E;   /* 读 GRAM */
    (void)LCD_RAM;                  /* 第一次读是 dummy */
    return LCD_RAM;
}

void LCD_Fill(uint16_t xs, uint16_t ys, uint16_t xe, uint16_t ye, uint16_t color)
{
    uint32_t n;

    if (s_width == 0U || s_height == 0U) {
        return;
    }
    if (xs >= s_width)  { xs = s_width - 1U;  }
    if (ye >= s_height) { ye = s_height - 1U; }
    if (xe >= s_width)  { xe = s_width - 1U;  }
    if (ys >= s_height) { ys = s_height - 1U; }
    if (xs > xe || ys > ye) {
        return;
    }

    LCD_SetWindow(xs, ys, xe, ye);

    n = (uint32_t)(xe - xs + 1U) * (uint32_t)(ye - ys + 1U);
    while (n-- != 0U) {
        LCD_RAM = color;
        /* 整屏 800x480 是一长段不让出 CPU 的写。看门狗若已打开，空闲任务喂不到。 */
        if ((n & 0x3FFFU) == 0U) {
            IWDG->KR = 0xAAAAU;
        }
    }
}

void LCD_Clear(uint16_t color)
{
    if (s_width == 0U || s_height == 0U) {
        return;
    }
    LCD_Fill(0, 0, (uint16_t)(s_width - 1U), (uint16_t)(s_height - 1U), color);
}

void LCD_WritePixels(const uint16_t *pix, uint32_t count)
{
    uint32_t i;

    if (pix == NULL) {
        return;
    }
    for (i = 0; i < count; i++) {
        LCD_RAM = pix[i];
        if ((i & 0x3FFFU) == 0U) {
            IWDG->KR = 0xAAAAU;
        }
    }
}

void LCD_Blit(uint16_t xs, uint16_t ys, uint16_t w, uint16_t h,
              const uint16_t *pix, uint32_t count)
{
    uint32_t n;

    if (pix == NULL || w == 0U || h == 0U || s_width == 0U || s_height == 0U) {
        return;
    }
    if (xs >= s_width || ys >= s_height) {
        return;
    }
    if ((uint32_t)xs + w > s_width) {
        w = (uint16_t)(s_width - xs);
    }
    if ((uint32_t)ys + h > s_height) {
        h = (uint16_t)(s_height - ys);
    }
    n = (uint32_t)w * (uint32_t)h;
    if (count < n) {
        n = count;
    }
    LCD_SetWindow(xs, ys, (uint16_t)(xs + w - 1U), (uint16_t)(ys + h - 1U));
    LCD_WritePixels(pix, n);
}

/*
 * 屏幕和 PSRAM 共用 D0..D15 / NWE / A0，只靠 NE3 / NE4 区分。
 * 若屏幕片选实际没跟着 NE3 走，CPU 写 PSRAM 时屏幕也会当成写入：
 * A0=1 变成像素，A0=0 变成命令。测试区在 PSRAM 最末端，两个堆都用不到，
 * 地址 bit1=1 让 A0=1，漏过去也只会是像素，不会变成命令。
 */
#define LCD_BUS_TEST_PSRAM  0x6C0FE002UL
#define LCD_BUS_TEST_WORDS  1024U
#define LCD_BUS_TEST_ROWS   40U

void LCD_BusTest(void)
{
    static uint16_t save[LCD_BUS_TEST_WORDS];
    volatile uint16_t *ps = (volatile uint16_t *)LCD_BUS_TEST_PSRAM;
    uint32_t n;
    uint32_t i;
    uint32_t k;

    if (s_width == 0U || s_height < LCD_BUS_TEST_ROWS * 4U) {
        return;
    }
    LCD_Clear(LCD_COLOR_BLACK);
    n = (uint32_t)s_width * LCD_BUS_TEST_ROWS;

    __disable_irq();
    for (i = 0; i < LCD_BUS_TEST_WORDS; i++) {
        save[i] = ps[i * 2U];
    }
    LCD_SetWindow(0, 0, (uint16_t)(s_width - 1U), (uint16_t)(s_height - 1U));
    for (i = 0; i < n; i++) {
        LCD_RAM = LCD_COLOR_GREEN;
    }
    IWDG->KR = 0xAAAAU;
    /* 只写 PSRAM，一个字节都不写 LCD。约 41k 次，漏过去就是 50 多行红色 */
    for (k = 0; k < 40U; k++) {
        for (i = 0; i < LCD_BUS_TEST_WORDS; i++) {
            ps[i * 2U] = LCD_COLOR_RED;
        }
    }
    IWDG->KR = 0xAAAAU;
    for (i = 0; i < n; i++) {
        LCD_RAM = LCD_COLOR_BLUE;
    }
    for (i = 0; i < LCD_BUS_TEST_WORDS; i++) {
        ps[i * 2U] = save[i];
    }
    __enable_irq();
    IWDG->KR = 0xAAAAU;

    os_printf(KERN_REPORT "lcd bus: scan mode %u, %ux%u\r\n",
              (unsigned)s_scan_mode, (unsigned)s_width, (unsigned)s_height);
    os_printf(KERN_REPORT "lcd bus: top 40 rows GREEN, then BLUE right below = OK\r\n");
    os_printf(KERN_REPORT "lcd bus: RED band between GREEN and BLUE = PSRAM writes leak into LCD "
              "(LCD CS not isolated from NE4)\r\n");
}

/* =====================================================================
 * 7. 文本
 * ===================================================================== */

void LCD_ShowChar(uint16_t x, uint16_t y, char ch,
                  uint16_t fc, uint16_t bc, uint8_t scale)
{
    const uint8_t *p;
    uint8_t        idx;
    uint8_t        row;
    uint8_t        col;
    uint8_t        bits;
    uint16_t       color;
    uint16_t       w;
    uint16_t       h;

    if (scale == 0U) {
        scale = 1U;
    }
    w = (uint16_t)(LCD_FONT_W * scale);
    h = (uint16_t)(LCD_FONT_H * scale);

    if (s_width == 0U || (uint16_t)(x + w) > s_width ||
        (uint16_t)(y + h) > s_height) {
        return;
    }

    idx = (uint8_t)ch;
    if (idx < 0x20U || idx > 0x7EU) {
        idx = (uint8_t)'?';
    }
    p = lcd_font_1608[idx - 0x20U];

    /* 整屏测试已经确认：窗口里先走完一行（X），再换下一行（Y）。 */
    LCD_SetWindow(x, y, (uint16_t)(x + w - 1U), (uint16_t)(y + h - 1U));
    for (row = 0; row < LCD_FONT_H; row++) {
        uint8_t sy;

        bits = p[row];
        for (sy = 0; sy < scale; sy++) {
            for (col = 0; col < LCD_FONT_W; col++) {
                uint8_t sx;

                color = ((bits & (uint8_t)(0x80U >> col)) != 0U) ? fc : bc;
                for (sx = 0; sx < scale; sx++) {
                    LCD_RAM = color;
                }
            }
        }
    }
}

void LCD_ShowString(uint16_t x, uint16_t y, const char *str,
                    uint16_t fc, uint16_t bc, uint8_t scale)
{
    if (scale == 0U) {
        scale = 1U;
    }
    if (str == NULL) {
        return;
    }

    while (*str != '\0') {
        if (*str == '\r') {
            str++;
            continue;
        }
        if (*str == '\n') {
            x = 0;
            y = (uint16_t)(y + LCD_FONT_H * scale);
            str++;
            if ((uint16_t)(y + LCD_FONT_H * scale) > s_height) {
                break;
            }
            continue;
        }
        if ((uint16_t)(x + LCD_FONT_W * scale) > s_width) {
            x = 0;
            y = (uint16_t)(y + LCD_FONT_H * scale);
        }
        if ((uint16_t)(y + LCD_FONT_H * scale) > s_height) {
            break;
        }
        LCD_ShowChar(x, y, *str, fc, bc, scale);
        x = (uint16_t)(x + LCD_FONT_W * scale);
        str++;
    }
}

/* =====================================================================
 * 8. 自检画面
 * ===================================================================== */

void LCD_TestPattern(void)
{
    if (s_width == 0U || s_height == 0U) {
        return;
    }

    /* 上红下绿，先确认整屏还在。 */
    LCD_Fill(0, 0, (uint16_t)(s_width - 1U),
             (uint16_t)(s_height / 2U - 1U), LCD_COLOR_RED);
    LCD_Fill(0, (uint16_t)(s_height / 2U),
             (uint16_t)(s_width - 1U), (uint16_t)(s_height - 1U),
             LCD_COLOR_GREEN);

    /*
     * 黄块左右都留出红/绿边。列窗口生效时它是中间一块，
     * 不生效时会再次变成铺满整行的黄带。
     */
    LCD_Fill(160, 80, (uint16_t)(s_width - 160U), 280, LCD_COLOR_YELLOW);
    LCD_ShowString(200, 120, "LCD OK", LCD_COLOR_BLACK, LCD_COLOR_YELLOW, 5);
}

#endif /* LCD_ENABLE */
