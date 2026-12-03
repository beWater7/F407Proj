/*
 * 低功耗策略。
 *
 * 浅睡：空闲任务里执行 WFI，时钟和外设照常。系统节拍每 1ms 会把内核叫醒。
 * 停时钟：主时钟停掉，内存还在。只有按键或 RTC 能叫醒。出来后要自己把
 * 主时钟、串口、系统节拍接回去。看门狗用自己的慢时钟，停时钟期间仍在走。
 */

#include "pwr_policy.h"

#include "FreeRTOS.h"
#include "task.h"

#include "stm32f4xx.h"
#include "stm32f4xx_gpio.h"
#include "stm32f4xx_rcc.h"
#include "stm32f4xx_pwr.h"
#include "stm32f4xx_exti.h"
#include "stm32f4xx_syscfg.h"
#include "stm32f4xx_rtc.h"
#include "misc.h"

#include "bsp_usart.h"
#include "hal_board.h"
#include "hal_led.h"

#include <stdio.h>

extern void SystemInit(void);

static volatile uint8_t s_hold[PWR_CLIENT_NUM];
static volatile uint32_t s_hold_total;
static volatile int s_sleep_on = 1;
static volatile uint32_t s_sleep_count;
static volatile uint32_t s_stop_wakes;

void RTC_WKUP_IRQHandler(void)
{
    if (RTC_GetITStatus(RTC_IT_WUT) != RESET) {
        RTC_ClearITPendingBit(RTC_IT_WUT);
    }
    EXTI_ClearITPendingBit(EXTI_Line22);
    s_stop_wakes++;
}

static void arm_key_wake(void)
{
    EXTI_InitTypeDef exti;
    NVIC_InitTypeDef nvic;

    RCC_APB2PeriphClockCmd(RCC_APB2Periph_SYSCFG, ENABLE);
    SYSCFG_EXTILineConfig(EXTI_PortSourceGPIOA, EXTI_PinSource0);

    exti.EXTI_Line = EXTI_Line0;
    exti.EXTI_Mode = EXTI_Mode_Interrupt;
    exti.EXTI_Trigger = EXTI_Trigger_Rising;
    exti.EXTI_LineCmd = ENABLE;
    EXTI_Init(&exti);
    EXTI_ClearITPendingBit(EXTI_Line0);

    nvic.NVIC_IRQChannel = EXTI0_IRQn;
    nvic.NVIC_IRQChannelPreemptionPriority = 6;
    nvic.NVIC_IRQChannelSubPriority = 0;
    nvic.NVIC_IRQChannelCmd = ENABLE;
    NVIC_Init(&nvic);
}

static void arm_rtc_wake(void)
{
    EXTI_InitTypeDef exti;
    NVIC_InitTypeDef nvic;

    RCC_APB1PeriphClockCmd(RCC_APB1Periph_PWR, ENABLE);
    PWR_BackupAccessCmd(ENABLE);
    RCC_LSICmd(ENABLE);
    while (RCC_GetFlagStatus(RCC_FLAG_LSIRDY) == RESET) {
        hal_board_feed_watchdog();
    }
    if ((RCC->BDCR & RCC_BDCR_RTCSEL) == 0U) {
        RCC_RTCCLKConfig(RCC_RTCCLKSource_LSI);
    }
    RCC_RTCCLKCmd(ENABLE);
    RTC_WaitForSynchro();

    RTC_WakeUpCmd(DISABLE);
    while (RTC_GetFlagStatus(RTC_FLAG_WUTWF) == RESET) {
        hal_board_feed_watchdog();
    }
    /* RTCCLK/16。LSI 约 32kHz 时大约 2 秒，短于看门狗的 8 秒。 */
    RTC_WakeUpClockConfig(RTC_WakeUpClock_RTCCLK_Div16);
    RTC_SetWakeUpCounter(4000);
    RTC_ClearITPendingBit(RTC_IT_WUT);
    EXTI_ClearITPendingBit(EXTI_Line22);
    RTC_ITConfig(RTC_IT_WUT, ENABLE);
    RTC_WakeUpCmd(ENABLE);

    exti.EXTI_Line = EXTI_Line22;
    exti.EXTI_Mode = EXTI_Mode_Interrupt;
    exti.EXTI_Trigger = EXTI_Trigger_Rising;
    exti.EXTI_LineCmd = ENABLE;
    EXTI_Init(&exti);

    nvic.NVIC_IRQChannel = RTC_WKUP_IRQn;
    nvic.NVIC_IRQChannelPreemptionPriority = 6;
    nvic.NVIC_IRQChannelSubPriority = 0;
    nvic.NVIC_IRQChannelCmd = ENABLE;
    NVIC_Init(&nvic);
}

static void disarm_rtc_wake(void)
{
    RTC_WakeUpCmd(DISABLE);
    RTC_ITConfig(RTC_IT_WUT, DISABLE);
    NVIC_DisableIRQ(RTC_WKUP_IRQn);
}

/*
 * 板级串口初始化会打开接收中断，但本演示没有 USART1 中断函数。
 * 中断一进来就进启动文件里的死循环，所以第一个字符之后串口再无反应。
 * 控制台是轮询读接收寄存器的，这里把接收中断关掉。
 */
static void usart_rx_poll_only(void)
{
    USART_ITConfig(DEBUG_USART, USART_IT_RXNE, DISABLE);
    USART_ITConfig(DEBUG_USART, USART_IT_IDLE, DISABLE);
    NVIC_DisableIRQ(DEBUG_USART_IRQ);
    NVIC_ClearPendingIRQ(DEBUG_USART_IRQ);
}

static void clocks_back(void)
{
    SystemInit();
    Debug_USART_Config();
    usart_rx_poll_only();
    SysTick_Config(configCPU_CLOCK_HZ / configTICK_RATE_HZ);
}

void pwr_policy_init(void)
{
    usart_rx_poll_only();
    arm_key_wake();
}

void pwr_hold(pwr_client_t who)
{
    if ((unsigned)who >= PWR_CLIENT_NUM || s_hold[who]) {
        return;
    }
    taskENTER_CRITICAL();
    s_hold[who] = 1;
    s_hold_total++;
    taskEXIT_CRITICAL();
}

void pwr_release(pwr_client_t who)
{
    if ((unsigned)who >= PWR_CLIENT_NUM || !s_hold[who]) {
        return;
    }
    taskENTER_CRITICAL();
    s_hold[who] = 0;
    if (s_hold_total > 0) {
        s_hold_total--;
    }
    taskEXIT_CRITICAL();
}

int pwr_is_held(pwr_client_t who)
{
    if ((unsigned)who >= PWR_CLIENT_NUM) {
        return 0;
    }
    return s_hold[who] ? 1 : 0;
}

uint32_t pwr_hold_total(void)
{
    return s_hold_total;
}

void pwr_sleep_set(int enable)
{
    s_sleep_on = enable ? 1 : 0;
}

int pwr_sleep_enabled(void)
{
    return s_sleep_on;
}

uint32_t pwr_sleep_count(void)
{
    return s_sleep_count;
}

uint32_t pwr_stop_wakes(void)
{
    return s_stop_wakes;
}

void pwr_idle(void)
{
    hal_board_feed_watchdog();
    if (!s_sleep_on || s_hold_total != 0) {
        return;
    }
    s_sleep_count++;
    __WFI();
}

int pwr_enter_stop(void)
{
    if (s_hold_total != 0) {
        printf("stop refused: hold=%lu\r\n", (unsigned long)s_hold_total);
        return -1;
    }

    printf("stop: KEY1 (PA0) wakes. RTC feeds the watchdog.\r\n");
    while (USART_GetFlagStatus(DEBUG_USART, USART_FLAG_TC) == RESET) {
    }
    hal_led_set_color(HAL_LED_COLOR_OFF);

    vTaskSuspendAll();
    SysTick->CTRL &= ~SysTick_CTRL_TICKINT_Msk;
    arm_rtc_wake();
    s_stop_wakes = 0;

    for (;;) {
        hal_board_feed_watchdog();
        PWR_EnterSTOPMode(PWR_MainRegulator_ON, PWR_STOPEntry_WFI);
        clocks_back();
        if (GPIO_ReadInputDataBit(GPIOA, GPIO_Pin_0) == Bit_SET) {
            break;
        }
    }

    disarm_rtc_wake();
    clocks_back();
    hal_board_feed_watchdog();
    (void)xTaskResumeAll();
    printf("run: stop wakes=%lu\r\n", (unsigned long)s_stop_wakes);
    return 0;
}
