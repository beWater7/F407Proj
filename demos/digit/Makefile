# demos/digit — 手写数字识别演示
#
#   make -C demos/digit       -> build/digit_demo.bin
#   顶层: make demo-digit     -> dist/digit_demo.bin
#
# 独立固件，烧到内部 Flash APP1（0x08008000, 352KB），会顶替产品固件。
# 不编 LVGL、网络、相册。权重在 src/nn_weights.c，由 tools/digit/train_digit.py 生成。

PROJECT     := digit_demo
PROJECT_DIR := $(CURDIR)
PROJ_ROOT   := $(abspath ../..)
BUILD_DIR   := build
OBJ_DIR     := $(BUILD_DIR)/obj

SOC   ?= stm32f4
BOARD ?= f407zg
COMPONENT := $(PROJ_ROOT)/component
PLATFORM  := $(PROJ_ROOT)/platform
APP       := $(PROJ_ROOT)/app

ifndef PREFIX
PREFIX = arm-none-eabi-
endif

CC      = $(PREFIX)gcc
AS      = $(PREFIX)gcc -x assembler-with-cpp
LD      = $(PREFIX)gcc
OBJCOPY = $(PREFIX)objcopy

MACRO_SUPPORT = -DUSE_STDPERIPH_DRIVER -DSTM32F40_41xxx

CFLAGS = -Wall -Os -ffunction-sections -fdata-sections \
         -mcpu=cortex-m4 -mthumb -mfpu=fpv4-sp-d16 -mfloat-abi=softfp \
         $(MACRO_SUPPORT) \
         -Werror=implicit-function-declaration -Werror=return-type \
         -Wno-incompatible-pointer-types -Wno-int-conversion

LDFLAGS = -T $(PLATFORM)/boards/$(BOARD)/link_app1.ld \
          -Wl,--gc-sections -Wl,-L,$(PLATFORM)/boards/$(BOARD) \
          -Wl,-Map=$(BUILD_DIR)/$(PROJECT).map \
          -Wl,--print-memory-usage --specs=nano.specs -lm

ifeq ($(V),1)
Q :=
else
Q := @
endif

INCLUDE_PATH = \
	-I $(APP)/Libraries/STM32F4xx_StdPeriph_Driver/inc \
	-I $(APP)/Libraries/CMSIS/Include \
	-I $(APP)/Libraries/CMSIS/Device/ST/STM32F4xx/Include \
	-I $(COMPONENT)/FreeRTOS/include \
	-I $(COMPONENT)/FreeRTOS/port/gcc \
	-I $(COMPONENT)/shell \
	-I $(PROJ_ROOT)/common \
	-I $(PLATFORM)/hal \
	-I $(PLATFORM)/$(SOC) \
	-I $(PLATFORM)/boards/$(BOARD) \
	-I $(APP)/config \
	-I $(APP)/User/malloc \
	-I $(PROJECT_DIR)/include

INCLUDE_PATH += $(addprefix -I,$(shell find $(PLATFORM)/$(SOC)/include $(APP)/User/h -type d 2>/dev/null))

ASM_SRCS := \
	$(APP)/Libraries/CMSIS/Device/ST/STM32F4xx/Source/Templates/gcc/startup_stm32f40xx.s \
	$(APP)/Libraries/CMSIS/Device/ST/STM32F4xx/Source/Templates/gcc/reset_handler.s

STDPERIPH := $(APP)/Libraries/STM32F4xx_StdPeriph_Driver/src
STDPERIPH_SRCS := \
	$(STDPERIPH)/misc.c \
	$(STDPERIPH)/stm32f4xx_rcc.c \
	$(STDPERIPH)/stm32f4xx_gpio.c \
	$(STDPERIPH)/stm32f4xx_usart.c \
	$(STDPERIPH)/stm32f4xx_spi.c \
	$(STDPERIPH)/stm32f4xx_tim.c \
	$(STDPERIPH)/stm32f4xx_flash.c \
	$(STDPERIPH)/stm32f4xx_dma.c \
	$(STDPERIPH)/stm32f4xx_exti.c \
	$(STDPERIPH)/stm32f4xx_syscfg.c \
	$(STDPERIPH)/stm32f4xx_pwr.c \
	$(STDPERIPH)/stm32f4xx_rtc.c \
	$(STDPERIPH)/stm32f4xx_fsmc.c \
	$(STDPERIPH)/stm32f4xx_iwdg.c

PLATFORM_SRCS := \
	$(PLATFORM)/$(SOC)/stm32f4xx_it.c \
	$(PLATFORM)/$(SOC)/drivers/hal/hal_board_f4.c \
	$(PLATFORM)/$(SOC)/drivers/hal/hal_cpu_f4.c \
	$(PLATFORM)/$(SOC)/drivers/hal/hal_flash_f4.c \
	$(PLATFORM)/$(SOC)/drivers/hal/hal_key_f4.c \
	$(PLATFORM)/$(SOC)/drivers/hal/hal_led_f4.c \
	$(PLATFORM)/$(SOC)/drivers/hal/hal_rtc_f4.c \
	$(PLATFORM)/$(SOC)/drivers/hal/hal_uart_f4.c \
	$(PLATFORM)/$(SOC)/drivers/usart/bsp_usart.c \
	$(PLATFORM)/$(SOC)/drivers/usart/rx_data_queue.c \
	$(PLATFORM)/$(SOC)/drivers/spiFlash/bsp_spi_flash.c \
	$(PLATFORM)/$(SOC)/drivers/internalFlash/bsp_internalFlash.c \
	$(PLATFORM)/$(SOC)/drivers/SRAM/bsp_sram.c \
	$(PLATFORM)/$(SOC)/drivers/sysTick/bsp_systick.c \
	$(PLATFORM)/$(SOC)/drivers/timer/bsp_timer.c \
	$(PLATFORM)/$(SOC)/drivers/dwt_delay/core_delay.c \
	$(PLATFORM)/$(SOC)/drivers/key/bsp_key.c \
	$(PLATFORM)/$(SOC)/drivers/led/bsp_led.c \
	$(PLATFORM)/$(SOC)/drivers/rtc/bsp_rtc.c \
	$(PLATFORM)/$(SOC)/drivers/lcd/bsp_lcd.c \
	$(PLATFORM)/$(SOC)/drivers/lcd/bsp_lcd_touch.c \
	$(PLATFORM)/$(SOC)/drivers/lcd/lcd_font_1608.c

RUNTIME_SRCS := \
	$(APP)/User/app/osHal/os_task.c \
	$(APP)/User/app/osHal/os_debug.c \
	$(APP)/User/app/osHal/os_hooks.c \
	$(APP)/User/app/syscalls.c \
	$(APP)/User/malloc/malloc.c

C_SRCS := \
	$(APP)/Libraries/CMSIS/Device/ST/STM32F4xx/Source/Templates/system_stm32f4xx.c \
	$(STDPERIPH_SRCS) \
	$(shell find $(COMPONENT)/FreeRTOS/port/gcc -name '*.c') \
	$(shell find $(COMPONENT)/FreeRTOS/src -name '*.c') \
	$(PLATFORM_SRCS) \
	$(RUNTIME_SRCS) \
	$(wildcard $(PROJECT_DIR)/src/*.c)

SRC_TO_OBJ = $(addprefix $(OBJ_DIR)/,$(patsubst $(PROJ_ROOT)/%,%,$(patsubst %.c,%.o,$(patsubst %.s,%.o,$(1)))))
ASM_OBJS := $(call SRC_TO_OBJ,$(ASM_SRCS))
C_OBJS   := $(call SRC_TO_OBJ,$(C_SRCS))
OBJS     := $(ASM_OBJS) $(C_OBJS)

.DEFAULT_GOAL := all

.PHONY: all clean
all: $(BUILD_DIR)/$(PROJECT).bin

$(BUILD_DIR)/$(PROJECT).elf: $(OBJS)
	@mkdir -p $(BUILD_DIR)
	@echo "LD  $@ (APP1 @ 0x08008000)"
	$(Q)$(LD) $(CFLAGS) $(INCLUDE_PATH) $^ $(LDFLAGS) -o $@

$(BUILD_DIR)/$(PROJECT).bin: $(BUILD_DIR)/$(PROJECT).elf
	@echo "BIN $@"
	$(Q)$(OBJCOPY) -O binary $< $@

$(OBJ_DIR)/$(APP)/Libraries/%.o: CFLAGS += -Wno-deprecated -Wno-unused-parameter
$(OBJ_DIR)/$(PLATFORM)/%.o: CFLAGS += -Wno-unused-variable -Wno-unused-function -Wno-unused-but-set-variable

$(OBJ_DIR)/%.o: $(PROJ_ROOT)/%.c
	@mkdir -p $(dir $@)
	@echo "CC  $<"
	$(Q)$(CC) $(CFLAGS) $(INCLUDE_PATH) -c $< -o $@

$(OBJ_DIR)/%.o: $(PROJ_ROOT)/%.s
	@mkdir -p $(dir $@)
	@echo "AS  $<"
	$(Q)$(AS) $(CFLAGS) $(INCLUDE_PATH) -c $< -o $@

clean:
	rm -rf $(BUILD_DIR)
