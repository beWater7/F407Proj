/*
 * usb_dc_f407.c — CherryUSB device 移植层（STM32F407 OTG_FS + 内嵌 FS PHY）
 *
 * 为什么不用上游的 port/dwc2/usb_glue_st.c：
 *   它 #include "stm32f4xx_hal.h"，本工程是标准外设库，不能把 HAL 拖进来。
 *   这里用 CUSTOM 模式自己填 DWC2 的 FIFO/PHY 参数，并用 StdPeriph 配 GPIO/RCC。
 *
 * 只覆盖 device 侧：
 *   - dwc2_get_user_params()   FIFO/PHY 参数
 *   - usb_dc_low_level_init()  PA11/PA12 + 48MHz 时钟 + NVIC
 *   - usbd_dwc2_delay_ms()     DWT 忙等（可能在中断上下文调用，不能用 vTaskDelay）
 *   - OTG_FS_IRQHandler        转发到 USBD_IRQHandler(0)
 *
 * host 侧（PB14/PB15 + OTG_HS）见 README 里的说明，本板没有引出。
 */

#include <stdint.h>
#include <stdbool.h>

#include "stm32f4xx.h"
#include "usb_dwc2_param.h"

extern void USBD_IRQHandler(uint8_t busid);

/* OTG_FS 基地址。CMSIS 的 stm32f4xx.h 这份裁剪版没有 USB_OTG_FS_PERIPH_BASE，
 * 直接写死。OTG_HS 是 0x40040000。 */
#define USB_FS_PERIPH_BASE      0x50000000UL

/* ---------------- DWC2 参数 ----------------
 * STM32F407 的 OTG_FS 只有 320 words（1280 B）FIFO，slave-only，不能用 DMA。
 * 分配：RX 208 + EP0 16 + EP1(CDC INT) 32 + EP2(CDC BULK IN) 32 + EP3(MSC IN) 32
 *       = 320，正好用满。
 *
 * device_gccfg：
 *   bit16 PWRDWN      给内嵌收发器供电
 *   bit21 NOVBUSSENS  关闭 VBUS 检测。板上 PA9 是 USART1_TX，没有 VBUS 检测脚，
 *                     必须关掉，否则 core 一直认为没有插入。
 */
static const struct dwc2_user_params s_f407_fs_params = {
    .phy_type = DWC2_PHY_TYPE_PARAM_FS,
    .device_dma_enable = false,
    .device_dma_desc_enable = false,
    .device_rx_fifo_size = 208,
    .device_tx_fifo_size = {
        [0] = 16,   /* EP0  64 B + 状态 */
        [1] = 32,   /* CDC interrupt IN,64 B */
        [2] = 32,   /* CDC bulk IN,64 B */
        [3] = 32,   /* MSC bulk IN,64 B */
    },
    .device_gccfg = (1U << 16) | (1U << 21),
    .total_fifo_size = 320,
};

void dwc2_get_user_params(uint32_t reg_base, struct dwc2_user_params *params)
{
    (void)reg_base;
    *params = s_f407_fs_params;
}

/* ---------------- 延时 ----------------
 * usb_dc_dwc2.c 会在复位/初始化路径里调用，可能发生在中断上下文，
 * 所以用 DWT 周期计数器忙等，不依赖 FreeRTOS。
 */
static void f407_delay_us(uint32_t us)
{
    uint32_t start;
    uint32_t ticks;

    if (us == 0U) {
        return;
    }
    ticks = us * (SystemCoreClock / 1000000U);
    start = DWT->CYCCNT;
    while ((uint32_t)(DWT->CYCCNT - start) < ticks) {
    }
}

void usbd_dwc2_delay_ms(uint8_t ms)
{
    while (ms-- != 0U) {
        f407_delay_us(1000U);
    }
}

/* DWC2 用这个值计算 turnaround time，单位 Hz（AHB = HCLK = SystemCoreClock） */
uint32_t usbd_dwc2_get_system_clock(void)
{
    return SystemCoreClock;
}

/* ---------------- 底层初始化 ---------------- */
void usb_dc_low_level_init(uint8_t busid)
{
    GPIO_InitTypeDef gpio;

    (void)busid;

    /* DWT 时基：hal_board_init() 里一般已经开过，这里再确保一次 */
    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;

    RCC_AHB1PeriphClockCmd(RCC_AHB1Periph_GPIOA, ENABLE);

    gpio.GPIO_Pin = GPIO_Pin_11 | GPIO_Pin_12;
    gpio.GPIO_Mode = GPIO_Mode_AF;
    gpio.GPIO_Speed = GPIO_Speed_100MHz;
    gpio.GPIO_OType = GPIO_OType_PP;
    gpio.GPIO_PuPd = GPIO_PuPd_NOPULL;
    GPIO_Init(GPIOA, &gpio);

    /* PA11 = DM, PA12 = DP,AF10 = OTG1_FS */
    GPIO_PinAFConfig(GPIOA, GPIO_PinSource11, GPIO_AF_OTG1_FS);
    GPIO_PinAFConfig(GPIOA, GPIO_PinSource12, GPIO_AF_OTG1_FS);

    RCC_AHB2PeriphClockCmd(RCC_AHB2Periph_OTG_FS, ENABLE);

    /* 注意：这里不用 NVIC_Init()。
     * 工程里 NVIC 优先级分组被 USART/key 来回设成 Group_1/Group_2，
     * NVIC_Init() 会按当前分组把优先级重新编码。CherryUSB 的 ISR 里会调用
     * FreeRTOS 的 FromISR API，必须保证原始优先级数值 >= 5
     * （configLIBRARY_MAX_SYSCALL_INTERRUPT_PRIORITY）。
     * NVIC_SetPriority() 直接写 IPR，不受分组影响。 */
    NVIC_SetPriority(OTG_FS_IRQn, 6);
    NVIC_EnableIRQ(OTG_FS_IRQn);
}

void usb_dc_low_level_deinit(uint8_t busid)
{
    (void)busid;

    NVIC_DisableIRQ(OTG_FS_IRQn);
    RCC_AHB2PeriphClockCmd(RCC_AHB2Periph_OTG_FS, DISABLE);
}

/* OTG_FS 中断向量 -> CherryUSB device 核心（busid = 0） */
void OTG_FS_IRQHandler(void)
{
    USBD_IRQHandler(0);
}
