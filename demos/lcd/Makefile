# demos/lcd — LCD 演示固件（相册 + 粒子动画）
#
#   make -C demos/lcd            -> build/lcd_demo.bin
#   顶层: make demo-lcd          -> dist/lcd_demo.bin
#
# 这是独立固件，直接烧到内部 Flash APP1（0x08008000, 352KB），
# 会顶替产品固件；恢复产品版重烧 dist/upg.bin。
#
# 与产品固件的关系：共用 platform/ 驱动和 app/User/app 里的通用运行层，
# 但不编 app/User/app/main.c 和 shell_control.c，所以没有网络 / HTTP / OTA。
#
# 源文件是显式列表，不靠 find + 正则排除。
# 加模块 = 在下面 C_SRCS 加一行；不需要的模块不会意外被带进来。

PROJECT    := lcd_demo
PROJECT_DIR := $(CURDIR)
PROJ_ROOT  := $(abspath ../..)
BUILD_DIR  := build
OBJ_DIR    := $(BUILD_DIR)/obj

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

STM32F4XX_CHIP = STM32F407xx

# ---- 编译选项 -----------------------------------------------------------
# 产品固件不再有 CONFIG_APP_LCD（屏只属于本 demo），这里也不需要这个宏。
# LV_CONF_INCLUDE_SIMPLE：让 LVGL 从 -I 路径里找 lv_conf.h（demos/lcd/include）
MACRO_SUPPORT = -DUSE_STDPERIPH_DRIVER -DSTM32F40_41xxx -DLV_CONF_INCLUDE_SIMPLE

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

# ---- 头文件路径 ---------------------------------------------------------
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
	-I $(PROJECT_DIR)/include \
	-I $(BUILD_DIR)

# platform 的 bsp 头与 app 的通用运行层头（排除 User/app：那是产品应用代码）
INCLUDE_PATH += $(addprefix -I,$(shell find $(PLATFORM)/$(SOC)/include $(APP)/User/h -type d 2>/dev/null))

# LVGL：umbrella 头在 component/lvgl/lvgl.h，公共头在 include/lvgl 下
LVGL_DIR := $(COMPONENT)/lvgl
INCLUDE_PATH += -I$(LVGL_DIR) -I$(LVGL_DIR)/include -I$(LVGL_DIR)/src

# ---- 源文件（显式） -----------------------------------------------------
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

# 板级驱动：只列 LCD 演示真正要用的
PLATFORM_SRCS := \
	$(PLATFORM)/$(SOC)/stm32f4xx_it.c \
	$(PLATFORM)/$(SOC)/drivers/hal/hal_board_f4.c \
	$(PLATFORM)/$(SOC)/drivers/hal/hal_cpu_f4.c \
	$(PLATFORM)/$(SOC)/drivers/hal/hal_flash_f4.c \
	$(PLATFORM)/$(SOC)/drivers/hal/hal_key_f4.c \
	$(PLATFORM)/$(SOC)/drivers/hal/hal_led_f4.c \
	$(PLATFORM)/$(SOC)/drivers/hal/hal_rtc_f4.c \
	$(PLATFORM)/$(SOC)/drivers/hal/hal_uart_f4.c \
	$(PLATFORM)/$(SOC)/drivers/hal/dts_f4.c \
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

# 通用运行层（与产品版共用）
RUNTIME_SRCS := \
	$(APP)/User/app/osHal/os_task.c \
	$(APP)/User/app/osHal/os_debug.c \
	$(APP)/User/app/osHal/os_hooks.c \
	$(APP)/User/app/osHal/os_platform.c \
	$(APP)/User/app/devMng/dev_manage.c \
	$(APP)/User/app/flashMng/flash_manage.c \
	$(APP)/User/app/flashMng/flash_part_table.c \
	$(APP)/User/app/shell/USART.c \
	$(APP)/User/app/syscalls.c \
	$(APP)/User/malloc/malloc.c \
	$(PROJ_ROOT)/common/crc.c

# LVGL：按配置裁剪，未启用的模块编译成空文件；src/libs 是第三方解码器，全关时跳过。
# *_aligned 字体只给 benchmark demo 用，直接排除。
LVGL_SRCS := $(shell find $(LVGL_DIR)/src -name '*.c' -not -path '*/src/libs/*' \
	-not -name '*_aligned.c')

C_SRCS := \
	$(APP)/Libraries/CMSIS/Device/ST/STM32F4xx/Source/Templates/system_stm32f4xx.c \
	$(STDPERIPH_SRCS) \
	$(shell find $(COMPONENT)/FreeRTOS/port/gcc -name '*.c') \
	$(shell find $(COMPONENT)/FreeRTOS/src -name '*.c') \
	$(COMPONENT)/shell/shell_src.c \
	$(COMPONENT)/shell/ustdio.c \
	$(COMPONENT)/shell/avltree.c \
	$(PLATFORM_SRCS) \
	$(RUNTIME_SRCS) \
	$(LVGL_SRCS) \
	$(BUILD_DIR)/dts_fallback.c \
	$(wildcard $(PROJECT_DIR)/src/*.c)

# ---- 目标文件 -----------------------------------------------------------
# 与产品版完全分开的 obj 目录，绝不写进 app/build
SRC_TO_OBJ = $(addprefix $(OBJ_DIR)/,$(patsubst $(PROJ_ROOT)/%,%,$(patsubst %.c,%.o,$(patsubst %.s,%.o,$(1)))))
ASM_OBJS := $(call SRC_TO_OBJ,$(ASM_SRCS))
C_OBJS   := $(call SRC_TO_OBJ,$(C_SRCS))
OBJS     := $(ASM_OBJS) $(C_OBJS)

GEN_DTB := $(PROJ_ROOT)/tools/pack/gen_dtb.py
BOARD_DTS := $(PLATFORM)/boards/$(BOARD)/$(BOARD).dts

.DEFAULT_GOAL := all

.PHONY: all dts clean size
all: dts $(BUILD_DIR)/$(PROJECT).bin

# 设备树：生成 dtb + 本 demo 自己的一份兜底 C 数组。
# 不复用 app/User/app/dts/dts_fallback.c，避免两个目标争同一个生成文件。
dts: $(BUILD_DIR)/dts_fallback.c

$(BUILD_DIR)/dts_fallback.c: $(BOARD_DTS) $(GEN_DTB)
	@mkdir -p $(BUILD_DIR)
	@echo "DTB $(BOARD_DTS) -> $@"
	@python3 "$(GEN_DTB)" "$(BOARD_DTS)" \
		--bin-out "$(BUILD_DIR)/$(BOARD).dtb" --c-out "$@"

$(BUILD_DIR)/$(PROJECT).elf: $(OBJS)
	@mkdir -p $(BUILD_DIR)
	@echo "LD  $@ (APP1 @ 0x08008000)"
	$(Q)$(LD) $(CFLAGS) $(INCLUDE_PATH) $^ $(LDFLAGS) -o $@

$(BUILD_DIR)/$(PROJECT).bin: $(BUILD_DIR)/$(PROJECT).elf
	@echo "BIN $@"
	$(Q)$(OBJCOPY) -O binary $< $@

# 第三方源码警告不刷屏
$(OBJ_DIR)/$(APP)/Libraries/%.o: CFLAGS += -Wno-deprecated -Wno-unused-parameter
$(OBJ_DIR)/$(PLATFORM)/%.o: CFLAGS += -Wno-unused-variable -Wno-unused-function -Wno-unused-but-set-variable
$(OBJ_DIR)/$(COMPONENT)/shell/%.o: CFLAGS += -Wno-unused-parameter -Wno-unused-variable
$(OBJ_DIR)/$(COMPONENT)/lvgl/%.o: CFLAGS += -Wno-unused-variable -Wno-unused-function \
	-Wno-unused-but-set-variable -Wno-missing-field-initializers -Wno-sign-compare

$(OBJ_DIR)/%.o: $(PROJ_ROOT)/%.c
	@mkdir -p $(dir $@)
	@echo "CC  $<"
	$(Q)$(CC) $(CFLAGS) $(INCLUDE_PATH) -c $< -o $@

$(OBJ_DIR)/%.o: $(PROJ_ROOT)/%.s
	@mkdir -p $(dir $@)
	@echo "AS  $<"
	$(Q)$(AS) $(CFLAGS) $(INCLUDE_PATH) -c $< -o $@

# 生成文件（dts_fallback.c）在 build 下，单独一条规则
$(OBJ_DIR)/build/dts_fallback.o: $(BUILD_DIR)/dts_fallback.c
	@mkdir -p $(dir $@)
	@echo "CC  $<"
	$(Q)$(CC) $(CFLAGS) $(INCLUDE_PATH) -c $< -o $@

# 用产品版同一套报告脚本看占用
size: $(BUILD_DIR)/$(PROJECT).elf
	@python3 "$(PROJ_ROOT)/tools/pack/mem_report.py" $< \
		--ld $(PLATFORM)/boards/$(BOARD)/link_app1.ld \
		--map $(BUILD_DIR)/$(PROJECT).map --top 10 --root "$(PROJ_ROOT)"

clean:
	rm -rf $(BUILD_DIR)

# clangd：本目录独立 compile_commands.json（勿与产品 app 合并）
.PHONY: compdb
compdb:
	@command -v bear >/dev/null 2>&1 || { echo "ERROR: bear not found (sudo apt install bear)"; exit 1; }
	rm -rf $(OBJ_DIR)
	bear --output $(PROJECT_DIR)/compile_commands.json -- $(MAKE) -j$$(nproc) $(BUILD_DIR)/$(PROJECT).elf
