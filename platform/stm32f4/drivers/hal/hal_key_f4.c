/* STM32F4 平台的按键适配实现 */
#include "hal_key.h"
#include "bsp_key.h"

void hal_key_init(void)
{
    Key_GPIO_Config();
}

int hal_key_is_pressed(hal_key_id_t id)
{
    switch (id) {
    case HAL_KEY_1:
        /* PA0：按下为高。调用方在定时拍里取样，这里只能读当前电平。 */
        return GPIO_ReadInputDataBit(KEY1_GPIO_PORT, KEY1_GPIO_PIN) == Bit_SET;
    case HAL_KEY_2:
        /* PC13：按下为低，和 EXTI 下降沿一致。 */
        return GPIO_ReadInputDataBit(KEY2_GPIO_PORT, KEY2_GPIO_PIN) == Bit_RESET;
    default:
        return 0;
    }
}
