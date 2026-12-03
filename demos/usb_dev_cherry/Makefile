# demos/usb_dev_cherry — CherryUSB device 演示（CDC ACM + MSC）
#
#   make -C demos/usb_dev_cherry   -> build/usb_dev_cherry.bin
#   顶层: make demo-usbdev         -> dist/usb_dev_cherry.bin
#
# 独立固件，烧到内部 Flash APP1（0x08008000, 352KB），会顶替产品固件。
# 硬件用板载 Micro-USB（PA11/PA12，OTG_FS 全速），接电脑后出现一个 COM 口
# 和一个 32KB 的 RAM 磁盘。
#
# 注意：Micro-USB 和 USB HOST(Type-A) 共用 D+/D-，做 device 时 HOST 口不能插东西。
#
# 与 demos/usb 的关系：同样是独立 demo，共用 platform/ 和 app/User/app 的运行层。
# 这里不编 ST 的 USB 库，也不编 FatFs；USB 部分用 component/cherryusb。

PROJECT     := usb_dev_cherry
PROJECT_DIR := $(CURDIR)
PROJ_ROOT   := $(abspath ../..)
BUILD_DIR   := build
OBJ_DIR     := $(BUILD_DIR)/obj

SOC   ?= stm32f4
BOARD ?= f407zg
COMPONENT := $(PROJ_ROOT)/component
PLATFORM  := $(PROJ_ROOT)/platform
APP       := $(PROJ_ROOT)/app
CHERRY    := $(COMPONENT)/cherryusb

ifndef PREFIX
PREFIX = arm-none-eabi-
endif

CC      = $(PREFIX)gcc
AS      = $(PREFIX)gcc -x assembler-with-cpp
LD      = $(PREFIX)gcc
OBJCOPY = $(PREFIX)objcopy

STM32F4XX_CHIP = STM32F407xx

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

# ---- 头文件路径 ---------------------------------------------------------
# 关键：CherryUSB 的 usbh_core.h/usb_core.h 和 ST 的 bsp/usb 头同名，
# 必须把 include/bsp/usb 从搜索路径里剔除（filter-out %/usb）。
INCLUDE_PATH = \
	-I $(CHERRY)/core \
	-I $(CHERRY)/common \
	-I $(CHERRY)/class/cdc \
	-I $(CHERRY)/class/msc \
	-I $(CHERRY)/osal \
	-I $(CHERRY)/port/dwc2 \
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

INCLUDE_PATH += $(addprefix -I,$(filter-out %/usb,$(shell find $(PLATFORM)/$(SOC)/include -type d 2>/dev/null)))
INCLUDE_PATH += $(addprefix -I,$(shell find $(APP)/User/h -type d 2>/dev/null))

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

# CherryUSB device 栈：核心 + CDC + MSC + FreeRTOS osal + DWC2 设备控制器
CHERRY_SRCS := \
	$(CHERRY)/core/usbd_core.c \
	$(CHERRY)/class/cdc/usbd_cdc_acm.c \
	$(CHERRY)/class/msc/usbd_msc.c \
	$(CHERRY)/osal/usb_osal_freertos.c \
	$(CHERRY)/port/dwc2/usb_dc_dwc2.c

# 移植层（StdPeriph 版 glue）+ 中断安全的日志输出
CHERRY_PORT_SRCS := \
	$(PLATFORM)/$(SOC)/drivers/usb_cherry/usb_dc_f407.c \
	$(PLATFORM)/$(SOC)/drivers/usb_cherry/usb_cherry_log.c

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
	$(PLATFORM)/$(SOC)/drivers/rtc/bsp_rtc.c

# 通用运行层（与产品版共用）
RUNTIME_SRCS := \
	$(APP)/User/app/osHal/os_task.c \
	$(APP)/User/app/osHal/os_debug.c \
	$(APP)/User/app/osHal/os_hooks.c \
	$(APP)/User/app/osHal/os_platform.c \
	$(APP)/User/app/shell/USART.c \
	$(APP)/User/app/syscalls.c \
	$(APP)/User/malloc/malloc.c

C_SRCS := \
	$(APP)/Libraries/CMSIS/Device/ST/STM32F4xx/Source/Templates/system_stm32f4xx.c \
	$(STDPERIPH_SRCS) \
	$(shell find $(COMPONENT)/FreeRTOS/port/gcc -name '*.c') \
	$(shell find $(COMPONENT)/FreeRTOS/src -name '*.c') \
	$(COMPONENT)/shell/shell_src.c \
	$(COMPONENT)/shell/ustdio.c \
	$(COMPONENT)/shell/avltree.c \
	$(CHERRY_SRCS) \
	$(CHERRY_PORT_SRCS) \
	$(PLATFORM_SRCS) \
	$(RUNTIME_SRCS) \
	$(wildcard $(PROJECT_DIR)/src/*.c)

# ---- 目标对象 -----------------------------------------------------------
SRC_TO_OBJ = $(addprefix $(OBJ_DIR)/,$(patsubst $(PROJ_ROOT)/%,%,$(patsubst %.c,%.o,$(patsubst %.s,%.o,$(1)))))
ASM_OBJS := $(call SRC_TO_OBJ,$(ASM_SRCS))
C_OBJS   := $(call SRC_TO_OBJ,$(C_SRCS))
OBJS     := $(ASM_OBJS) $(C_OBJS)

.DEFAULT_GOAL := all

.PHONY: all clean size compdb
all: $(BUILD_DIR)/$(PROJECT).bin

$(BUILD_DIR)/$(PROJECT).elf: $(OBJS)
	@mkdir -p $(BUILD_DIR)
	@echo "LD  $@ (APP1 @ 0x08008000)"
	$(Q)$(LD) $(CFLAGS) $(INCLUDE_PATH) $^ $(LDFLAGS) -o $@

$(BUILD_DIR)/$(PROJECT).bin: $(BUILD_DIR)/$(PROJECT).elf
	@echo "BIN $@"
	$(Q)$(OBJCOPY) -O binary $< $@

$(OBJ_DIR)/$(APP)/Libraries/%.o: CFLAGS += -Wno-deprecated -Wno-unused-parameter
$(OBJ_DIR)/$(PLATFORM)/%.o: CFLAGS += -Wno-unused-variable -Wno-unused-function -Wno-unused-but-set-variable -Wno-sign-compare
$(OBJ_DIR)/$(COMPONENT)/shell/%.o: CFLAGS += -Wno-unused-parameter -Wno-unused-variable
$(OBJ_DIR)/$(COMPONENT)/cherryusb/%.o: CFLAGS += -Wno-unused-parameter -Wno-unused-variable -Wno-sign-compare -Wno-missing-braces

$(OBJ_DIR)/%.o: $(PROJ_ROOT)/%.c
	@mkdir -p $(dir $@)
	@echo "CC  $<"
	$(Q)$(CC) $(CFLAGS) $(INCLUDE_PATH) -c $< -o $@

$(OBJ_DIR)/%.o: $(PROJ_ROOT)/%.s
	@mkdir -p $(dir $@)
	@echo "AS  $<"
	$(Q)$(AS) $(CFLAGS) $(INCLUDE_PATH) -c $< -o $@

size: $(BUILD_DIR)/$(PROJECT).elf
	@python3 "$(PROJ_ROOT)/tools/pack/mem_report.py" $< \
		--ld $(PLATFORM)/boards/$(BOARD)/link_app1.ld \
		--map $(BUILD_DIR)/$(PROJECT).map --top 10 --root "$(PROJ_ROOT)"

clean:
	rm -rf $(BUILD_DIR)

.PHONY: compdb
compdb:
	@command -v bear >/dev/null 2>&1 || { echo "ERROR: bear not found (sudo apt install bear)"; exit 1; }
	rm -rf $(OBJ_DIR)
	bear --output $(PROJECT_DIR)/compile_commands.json -- $(MAKE) -j$$(nproc) $(BUILD_DIR)/$(PROJECT).elf
