# 从 app/.config 生成 app_slot_cfg.h。
# boot / loader / app 都 include 本文件，菜单里切一次，三边一起变。
# 没有这一项、或 CONFIG_APP_DUAL_SLOT=y 时，保持双槽。

ifeq ($(origin PROJ_ROOT), undefined)
PROJ_ROOT := $(abspath $(dir $(lastword $(MAKEFILE_LIST)))/../../..)
endif
ifeq ($(origin BOARD), undefined)
BOARD := f407zg
endif

APP_KCONFIG := $(PROJ_ROOT)/app/.config
APP_SLOT_CFG := $(PROJ_ROOT)/platform/boards/$(BOARD)/app_slot_cfg.h
APP_LINK_GEN := $(PROJ_ROOT)/platform/boards/$(BOARD)/link_app_gen.ld
# 产品应用的链接脚本。演示固件仍用 link_app1.ld，不跟这个菜单走。
APP_LDSCRIPT := $(APP_LINK_GEN)

APP_DUAL_SLOT := 1
APP_FLASH_ORIGIN := 0x08008000
APP_FLASH_LENGTH := 352K
ifneq ($(wildcard $(APP_KCONFIG)),)
  ifneq ($(shell grep -c '^\# CONFIG_APP_DUAL_SLOT is not set' $(APP_KCONFIG)),0)
    APP_DUAL_SLOT := 0
    APP_FLASH_LENGTH := 992K
  endif
endif

define write_app_slot_cfg
	@mkdir -p $(dir $(APP_SLOT_CFG))
	@printf '%s\n' \
	  '/* generated from app/.config — do not edit */' \
	  '#define APP_DUAL_SLOT $(APP_DUAL_SLOT)' \
	  > $(APP_SLOT_CFG)
	@printf '%s\n' \
	  '/* generated from app/.config — do not edit */' \
	  'ENTRY(Reset_Handler)' \
	  '' \
	  'MEMORY' \
	  '{' \
	  '  FLASH (rx)      : ORIGIN = $(APP_FLASH_ORIGIN), LENGTH = $(APP_FLASH_LENGTH)' \
	  '  RAM   (xrw)     : ORIGIN = 0x20000000, LENGTH = 128K' \
	  '  PSRAM (xrw)     : ORIGIN = 0x6C000000, LENGTH = 1020K' \
	  '}' \
	  '' \
	  'INCLUDE link_app_sections.ld' \
	  > $(APP_LINK_GEN)
endef

ifneq ($(wildcard $(APP_KCONFIG)),)
$(APP_SLOT_CFG) $(APP_LINK_GEN): $(APP_KCONFIG)
	$(write_app_slot_cfg)
else
$(APP_SLOT_CFG) $(APP_LINK_GEN):
	$(write_app_slot_cfg)
endif
