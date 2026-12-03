# F407Proj 顶层构建
#
#   make          -> dist/{boot.bin,loader.bin,app.bin,upg.bin} + tools/xfer/xfer
#   make +web     -> 额外生成 dist/upg_web.bin
#   make boot     -> 只编固化 boot（烧一次）
#
PROJ    := $(abspath .)
DIST    := dist
BOARD   ?= f407zg
include $(PROJ)/platform/boards/$(BOARD)/app_slot.mk
.DEFAULT_GOAL := all

.PHONY: all boot loader app tools upg web +web dtb size size-boot size-loader size-app size-syms size-all demo-lcd demo-digit demo-lowpower demo-usb demo-usbdev clean help

all: boot loader app tools upg

help:
	@echo "make          编译 boot/loader/app，打包 dist/upg.bin，编 tools/xfer/xfer"
	@echo "make +web     同上并打包 dist/upg_web.bin（含网页）"
	@echo "make boot     只编固化 boot.bin（内部 Flash 0x08000000，基本不再更新）"
	@echo "make dtb      只重新生成 dist/<board>.dtb（改分区表后烧 dtb 用）"
	@echo "make demo-lcd 编 LCD 演示固件 -> dist/lcd_demo.bin（独立固件，烧到 APP1）"
	@echo "make demo-digit 编手写数字演示 -> dist/digit_demo.bin（独立固件，烧到 APP1）"
	@echo "make demo-lowpower 编低功耗演示 -> dist/lowpower_demo.bin（独立固件，烧到 APP1）"
	@echo "make demo-usb 编 USB Host (U盘) 演示 -> dist/usb_demo.bin（独立固件，烧到 APP1）"
	@echo "make demo-usbdev 编 CherryUSB device (CDC+MSC) 演示 -> dist/usb_dev_cherry.bin（独立固件）"
	@echo "make size     固件静态占用报告（内存区/段/按文件，类似 idf.py size）"
	@echo "make size-syms 按函数/变量列出最占地方的（SYMS=40 可调）"
	@echo "make size-all 一次看 boot + loader + app 三个镜像"
	@echo "make clean"
	@echo
	@echo "串口升级:  ./tools/xfer/xfer /dev/ttyUSB0 dist/upg.bin   （纯串口，无 pyocd/SWD 依赖）"
	@echo "           注意用 tools/xfer/xfer（make 刚编的），不要用 PATH 里旧的 /usr/local/bin/xfer"
	@echo "烧 dtb  :  ./tools/xfer/xfer /dev/ttyUSB0 dist/f407zg.dtb   （动态分区表，详见 loader/doc/07-dts-partition-table.md）"
	@echo "SWD 兜底:  ./flash.sh recover     # boot + 内部 loader 备份 + APP 双槽"

boot:
	$(MAKE) -C boot
	@mkdir -p $(DIST)
	@cp -f boot/build/boot.bin $(DIST)/boot.bin
	@echo "BOOT $(DIST)/boot.bin"

loader:
	$(MAKE) -C loader
	@mkdir -p $(DIST)
	@cp -f loader/build/loader.bin $(DIST)/loader.bin
	@echo "LOADER $(DIST)/loader.bin  ($$(wc -c < loader/build/loader.bin) bytes)"

app:
	$(MAKE) -C app
	@mkdir -p $(DIST)
	@cp -f app/build/app.bin $(DIST)/app.bin
	@cp -f app/build/app1.bin $(DIST)/app1.bin
	@if [ -f app/build/app2.bin ]; then cp -f app/build/app2.bin $(DIST)/app2.bin; else rm -f $(DIST)/app2.bin; fi
	@cp -f app/build/$(BOARD).dtb $(DIST)/$(BOARD).dtb
	@echo "APP $(DIST)/app.bin"
	@echo "DTB $(DIST)/$(BOARD).dtb   (烧 dtb: ./tools/xfer/xfer /dev/ttyUSB0 $(DIST)/$(BOARD).dtb)"

# 只重新生成 dtb 并拷贝到 dist（改 dts 后不用重编整个 app）
dtb:
	$(MAKE) -C app dts
	@mkdir -p $(DIST)
	@cp -f app/build/$(BOARD).dtb $(DIST)/$(BOARD).dtb
	@echo "DTB $(DIST)/$(BOARD).dtb   (烧 dtb: ./tools/xfer/xfer /dev/ttyUSB0 $(DIST)/$(BOARD).dtb)"
	@echo "详见 loader/doc/07-dts-partition-table.md"

tools:
	$(MAKE) -C tools
	@echo "TOOL tools/xfer/xfer"

# ---------------------------------------------------------------------------
# 静态占用报告（类似 ESP-IDF 的 idf.py size）
#   make size       APP1 镜像（最常看）
#   make size-all   boot + loader + app 三个镜像一起
#   TOP=40 make size  按文件列表列前 40 个，默认 15
# ---------------------------------------------------------------------------
SIZE_TOOL := tools/pack/mem_report.py
TOP ?= 15
SYMS ?= 25

size: size-app

size-app: app
	@python3 "$(PROJ)/$(SIZE_TOOL)" app/build/app1.elf \
		--ld $(APP_LDSCRIPT) \
		--map app/build/app1.map --top $(TOP) --root "$(PROJ)"

# 只看单个函数/变量谁最占地方
size-syms: app
	@python3 "$(PROJ)/$(SIZE_TOOL)" app/build/app1.elf \
		--ld $(APP_LDSCRIPT) \
		--syms $(SYMS) --root "$(PROJ)"

size-boot: boot
	@python3 "$(PROJ)/$(SIZE_TOOL)" boot/build/boot.elf \
		--ld platform/boards/$(BOARD)/boot.ld \
		--map boot/build/boot.map --top $(TOP) --root "$(PROJ)"

size-loader: loader
	@python3 "$(PROJ)/$(SIZE_TOOL)" loader/build/loader.elf \
		--ld platform/boards/$(BOARD)/loader.ld \
		--map loader/build/loader.map --top $(TOP) --root "$(PROJ)"

size-all: size-boot size-loader size-app

# ---------------------------------------------------------------------------
# LCD 演示固件：独立二进制，不带网络/HTTP/OTA。
# 烧到内部 Flash APP1（0x08008000），会顶替产品固件；
# 恢复产品版重烧 dist/upg.bin。
# ---------------------------------------------------------------------------
demo-lcd:
	$(MAKE) -C demos/lcd
	@mkdir -p $(DIST)
	@cp -f demos/lcd/build/lcd_demo.bin $(DIST)/lcd_demo.bin
	@echo "DEMO $(DIST)/lcd_demo.bin ($$(wc -c < demos/lcd/build/lcd_demo.bin) bytes)"
	@echo "烧录: ./tools/xfer/xfer /dev/ttyUSB0 $(DIST)/lcd_demo.bin"
	@echo "恢复: ./tools/xfer/xfer /dev/ttyUSB0 $(DIST)/upg.bin"

demo-digit:
	$(MAKE) -C demos/digit
	@mkdir -p $(DIST)
	@cp -f demos/digit/build/digit_demo.bin $(DIST)/digit_demo.bin
	@echo "DEMO $(DIST)/digit_demo.bin ($$(wc -c < demos/digit/build/digit_demo.bin) bytes)"
	@echo "烧录: ./tools/xfer/xfer /dev/ttyUSB0 $(DIST)/digit_demo.bin"
	@echo "恢复: ./tools/xfer/xfer /dev/ttyUSB0 $(DIST)/upg.bin"

demo-lowpower:
	$(MAKE) -C demos/lowpower
	@mkdir -p $(DIST)
	@cp -f demos/lowpower/build/lowpower_demo.bin $(DIST)/lowpower_demo.bin
	@echo "DEMO $(DIST)/lowpower_demo.bin ($$(wc -c < demos/lowpower/build/lowpower_demo.bin) bytes)"
	@echo "烧录: ./tools/xfer/xfer /dev/ttyUSB0 $(DIST)/lowpower_demo.bin"
	@echo "恢复: ./tools/xfer/xfer /dev/ttyUSB0 $(DIST)/upg.bin"

# ---------------------------------------------------------------------------
# USB Host 演示固件：OTG_FS + MSC，U 盘挂成 FatFs 卷 "0:"。
# 独立二进制，不带网络/HTTP/OTA；烧到 APP1 会顶替产品固件。
# ---------------------------------------------------------------------------
demo-usb:
	$(MAKE) -C demos/usb
	@mkdir -p $(DIST)
	@cp -f demos/usb/build/usb_demo.bin $(DIST)/usb_demo.bin
	@echo "DEMO $(DIST)/usb_demo.bin ($$(wc -c < demos/usb/build/usb_demo.bin) bytes)"
	@echo "烧录: ./tools/xfer/xfer /dev/ttyUSB0 $(DIST)/usb_demo.bin"
	@echo "恢复: ./tools/xfer/xfer /dev/ttyUSB0 $(DIST)/upg.bin"

# ---------------------------------------------------------------------------
# CherryUSB device 演示固件：CDC ACM + MSC(RAM 盘)，Micro-USB(PA11/PA12)。
# 独立二进制，不带网络/HTTP/OTA；烧到 APP1 会顶替产品固件。
# ---------------------------------------------------------------------------
demo-usbdev:
	$(MAKE) -C demos/usb_dev_cherry
	@mkdir -p $(DIST)
	@cp -f demos/usb_dev_cherry/build/usb_dev_cherry.bin $(DIST)/usb_dev_cherry.bin
	@echo "DEMO $(DIST)/usb_dev_cherry.bin ($$(wc -c < demos/usb_dev_cherry/build/usb_dev_cherry.bin) bytes)"
	@echo "烧录: ./tools/xfer/xfer /dev/ttyUSB0 $(DIST)/usb_dev_cherry.bin"
	@echo "恢复: ./tools/xfer/xfer /dev/ttyUSB0 $(DIST)/upg.bin"

upg: loader app
	@mkdir -p $(DIST)
	python3 "$(PROJ)/tools/pack/genUpgBin.py" --out-dir "$(DIST)"
	@cp -f "$(DIST)/upg.bin" "$(PROJ)/upg.bin"

+web web: loader app
	@mkdir -p $(DIST)
	python3 "$(PROJ)/tools/pack/genUpgBin.py" --with-web --out-dir "$(DIST)"
	@cp -f "$(DIST)/upg_web.bin" "$(PROJ)/upg_web.bin"

clean:
	$(MAKE) -C boot clean
	$(MAKE) -C loader clean
	$(MAKE) -C app clean
	$(MAKE) -C tools clean
	rm -rf "$(DIST)"
