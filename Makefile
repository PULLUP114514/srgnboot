BOOT_COMMON ?= $(CURDIR)/boot-common
IMAGES_DIR ?= $(abspath ../buildroot-next/output/images)
HOST_DIR ?= $(abspath $(IMAGES_DIR)/../host)
BUILD_DIR ?= $(abspath $(IMAGES_DIR)/../build)
OUT_DIR ?= $(CURDIR)/build
CROSS_COMPILE ?= $(HOST_DIR)/bin/riscv64-linux-
CC = $(CROSS_COMPILE)gcc
OBJCOPY = $(CROSS_COMPILE)objcopy
SIZE = $(CROSS_COMPILE)size
PYTHON ?= python3
DTC ?= $(HOST_DIR)/bin/dtc
HOSTCC ?= cc
TOUCH_IMAGE ?= $(IMAGES_DIR)/ch32-touch.bin

RECOVERY = $(BOOT_COMMON)/recovery
ZLIB_DIR ?= $(patsubst %/inflate.c,%,$(firstword $(sort $(wildcard $(BUILD_DIR)/libzlib-*/inflate.c))))
LIBFDT_DIR ?= $(patsubst %/fdt.c,%,$(firstword $(sort $(wildcard $(BUILD_DIR)/host-dtc-*/libfdt/fdt.c))))
ZLIB_SOURCES = $(addprefix $(ZLIB_DIR)/,inflate.c inffast.c inftrees.c crc32.c adler32.c zutil.c)
FDT_SOURCES = $(addprefix $(LIBFDT_DIR)/,fdt.c fdt_ro.c fdt_check.c fdt_rw.c fdt_wip.c fdt_overlay.c)
SOURCES = start.S main.c gunzip.c nand.c boot_logo.c $(RECOVERY)/runtime.c $(RECOVERY)/dram.c \
          $(RECOVERY)/display.c maintenance.c sha256.c touch.c touch-io.c \
          $(BOOT_COMMON)/ch32_flash.c $(BOOT_COMMON)/swio.c \
          payload.c payload-string.c payload-data.S $(ZLIB_SOURCES) $(FDT_SOURCES)
HEADERS = $(wildcard *.h $(RECOVERY)/*.h $(BOOT_COMMON)/*.h $(ZLIB_DIR)/*.h $(LIBFDT_DIR)/*.h)

CFLAGS = -march=rv64imac_zicsr_zifencei -mabi=lp64 -mcmodel=medany -Os \
         -g -ffreestanding -fno-builtin -fno-stack-protector -fno-pic \
         -fno-unwind-tables -fno-asynchronous-unwind-tables -ffunction-sections -fdata-sections
BOOT_CPPFLAGS = -I$(BOOT_COMMON) -I$(ZLIB_DIR) -I$(LIBFDT_DIR) -DZ_SOLO -DZ_TESTW=0 -DSRGNBOOT_C8
LDFLAGS = -nostdlib -static -no-pie -Wl,--gc-sections,--build-id=none
TEST_CFLAGS = -Wall -Wextra -Werror -I. -I$(BOOT_COMMON) -I$(HOST_DIR)/include
TEST_LDFLAGS = -L$(HOST_DIR)/lib -Wl,-rpath,$(HOST_DIR)/lib

.PHONY: all test clean
all: $(OUT_DIR)/srgnboot.bin

ifeq ($(findstring SRGNBOOT_QC_DDR,$(EXTRA_CPPFLAGS)),)
LATE = nand.c boot_logo.c $(RECOVERY)/display.c maintenance.c sha256.c touch.c touch-io.c \
       $(BOOT_COMMON)/ch32_flash.c $(BOOT_COMMON)/swio.c payload.c payload-string.c payload-data.S \
       $(FDT_SOURCES) flash.c dfu.c ota.c
SOURCES := $(filter-out $(LATE),$(SOURCES)) $(OUT_DIR)/late.o
BOOT_CPPFLAGS += -DSRGNBOOT_PACKED
LINK_SCRIPT = packed.ld
PACK_DATA = --payload $(OUT_DIR)/payload.bin
$(OUT_DIR)/late.o: $(LATE) $(HEADERS) $(OUT_DIR)/touch-meta.h $(OUT_DIR)/handoff.dtbo Makefile
	$(CC) $(CFLAGS) -I$(OUT_DIR) $(BOOT_CPPFLAGS) -Wa,-I,$(OUT_DIR) -nostdlib -r -o $@ $(LATE)
else
LINK_SCRIPT = $(RECOVERY)/link.ld
endif

$(OUT_DIR):
	mkdir -p $@

$(OUT_DIR)/handoff.dtbo: handoff.dts | $(OUT_DIR)
	$(DTC) -q -@ -I dts -O dtb -o $@ $<

$(OUT_DIR)/touch-meta.h: $(TOUCH_IMAGE) touch-meta.py | $(OUT_DIR)
	$(PYTHON) touch-meta.py $< $@

$(OUT_DIR)/srgnboot.elf: $(OUT_DIR)/touch-meta.h $(SOURCES) $(HEADERS) $(OUT_DIR)/handoff.dtbo $(LINK_SCRIPT) Makefile
	$(CC) $(CFLAGS) -I$(OUT_DIR) $(BOOT_CPPFLAGS) $(EXTRA_CPPFLAGS) -Wa,-I,$(OUT_DIR) $(LDFLAGS) \
		-Wl,--defsym=__logo_max=65536,-T,$(LINK_SCRIPT),-Map,$(OUT_DIR)/srgnboot.map -o $@ $(SOURCES)
	$(SIZE) $@

$(OUT_DIR)/srgnboot.raw: $(OUT_DIR)/srgnboot.elf
	$(OBJCOPY) -O binary -R .late $< $@
	if [ -n "$(PACK_DATA)" ]; then $(OBJCOPY) -O binary -j .late $< $(OUT_DIR)/payload.bin; fi

$(OUT_DIR)/srgnboot.bin: $(OUT_DIR)/srgnboot.raw $(RECOVERY)/egon.py
	$(PYTHON) $(RECOVERY)/egon.py $(PACK_DATA) --nm $(CROSS_COMPILE)nm --logo-elf $(OUT_DIR)/srgnboot.elf $< $@

test: all
	$(HOSTCC) $(TEST_CFLAGS) -ffunction-sections -fdata-sections $(TEST_LDFLAGS) -Wl,--gc-sections \
		-o $(OUT_DIR)/test-logo tests/test_logo.c boot_logo.c payload.c gunzip.c -lfdt -lz
	$(OUT_DIR)/test-logo $(OUT_DIR)/srgnboot.bin
	$(HOSTCC) $(TEST_CFLAGS) -Wa,-I,$(OUT_DIR) $(TEST_LDFLAGS) -o $(OUT_DIR)/test-payload \
		tests/test_payload.c payload.c gunzip.c payload-data.S -lfdt -lz
	$(OUT_DIR)/test-payload $(IMAGES_DIR)
	$(HOSTCC) $(TEST_CFLAGS) -I$(OUT_DIR) $(TEST_LDFLAGS) -o $(OUT_DIR)/test-touch tests/test_touch.c touch.c sha256.c -lfdt
	$(OUT_DIR)/test-touch $(TOUCH_IMAGE)
	$(HOSTCC) $(TEST_CFLAGS) -o $(OUT_DIR)/test-touch-i2c tests/test_touch_i2c.c
	$(OUT_DIR)/test-touch-i2c
	$(HOSTCC) $(TEST_CFLAGS) $(TEST_LDFLAGS) -o $(OUT_DIR)/test-flash tests/test_flash.c flash.c sha256.c -lfdt -lz
	$(OUT_DIR)/test-flash $(IMAGES_DIR)/opensbi.itb
	OUT_DIR="$(OUT_DIR)" HOST_DIR="$(HOST_DIR)" IMAGES_DIR="$(IMAGES_DIR)" $(PYTHON) tests/test_maintenance.py

clean:
	$(RM) $(addprefix $(OUT_DIR)/,payload.bin late.o handoff.dtbo touch-meta.h srgnboot.bin srgnboot.raw srgnboot.elf srgnboot.map \
		test-payload test-touch test-touch-i2c test-logo test-flash)
