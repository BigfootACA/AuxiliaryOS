# SPDX-License-Identifier: GPL-2.0-only
#
# Build the relocating boot image: stub + LZ4 payload + arm64 header.
#
# make -C utils/msm8916-boot-stub O=<outdir> KERNEL=<arm64 Image> [DTB=<dtb>]
#
# With DTB= the device tree is embedded between the stub code and the
# payload and its offset is stored at 0x2c of the arm64 Image header
# (DTB_OFFSET), where loaders look for an appended device tree.

TOP := $(abspath $(CURDIR)/../..)
OUT ?= $(if $(O),$(O),$(CURDIR)/out)
KERNEL ?=
DTB ?=
CROSS_COMPILE ?= aarch64-linux-gnu-
CC := $(CROSS_COMPILE)gcc
LD := $(CROSS_COMPILE)ld
NM := $(CROSS_COMPILE)nm
OBJCOPY := $(CROSS_COMPILE)objcopy

LOAD_ADDR ?= 0x80080000
KERNEL_ADDR ?= 0xa0000000
TEXT_OFFSET ?= 0x80000
STACK_SIZE ?= 0x4000

KERNEL_SIZE := $(shell stat -c %s $(KERNEL))
KERNEL_TEXT_OFFSET := 0x$(shell od -An -tx8 -j8 -N8 $(KERNEL) | tr -d ' \n')
KERNEL_ENTRY := $(shell printf '0x%x' $$(( $(KERNEL_ADDR) + $(KERNEL_TEXT_OFFSET) )))

CFLAGS := -O2 -ffreestanding -fno-stack-protector -fno-pic -fno-pie \
	-march=armv8-a -mgeneral-regs-only -fno-asynchronous-unwind-tables \
	-fno-unwind-tables -Wall -Wextra -Werror -I$(OUT)

LDFLAGS := -T $(CURDIR)/stub.ld --no-warn-rwx-segments \
	--defsym=STUB_LOAD_ADDR=$(LOAD_ADDR) \
	--defsym=STUB_STACK_SIZE=$(STACK_SIZE)

stub-objs := $(OUT)/stub.o $(OUT)/decompress.o $(OUT)/payload.o
ifneq ($(strip $(DTB)),)
stub-objs += $(OUT)/dtb.o
endif

all: $(OUT)/stub.img

$(OUT):
	mkdir -p $@

$(OUT)/payload.h: $(KERNEL) | $(OUT)
	printf '%s\n' '#define STUB_KERNEL_ADDR $(KERNEL_ADDR)' \
		'#define STUB_KERNEL_ENTRY $(KERNEL_ENTRY)' \
		'#define STUB_KERNEL_SIZE $(KERNEL_SIZE)' \
		'#define STUB_TEXT_OFFSET $(TEXT_OFFSET)' > $@.new
	mv -f $@.new $@

$(OUT)/payload.lz4: $(KERNEL) | $(OUT)
	lz4 -l -9 -B4 --no-frame-crc -f $< $@

$(OUT)/payload.S: $(OUT)/payload.lz4 | $(OUT)
	printf '%s\n' '.section .payload,"a"' '.global payload_start' \
		'payload_start:' '.incbin "$(OUT)/payload.lz4"' \
		'.global payload_end' 'payload_end:' > $@

$(OUT)/dtb.S: $(DTB) | $(OUT)
	printf '%s\n' '.section .dtb,"a"' '.global stub_dtb_start' \
		'stub_dtb_start:' '.incbin "$(DTB)"' \
		'.global stub_dtb_end' 'stub_dtb_end:' > $@.new
	mv -f $@.new $@

$(OUT)/decompress.o: $(CURDIR)/decompress.c $(OUT)/payload.h | $(OUT)
	$(CC) $(CFLAGS) -c -o $@ $<

$(OUT)/stub.o: $(CURDIR)/stub.S $(OUT)/payload.h | $(OUT)
	$(CC) $(CFLAGS) -c -o $@ $<

$(OUT)/payload.o: $(OUT)/payload.S | $(OUT)
	$(CC) -c -o $@ $<

$(OUT)/dtb.o: $(OUT)/dtb.S | $(OUT)
	$(CC) -c -o $@ $<

$(OUT)/stub.elf: $(stub-objs)
	$(LD) $(LDFLAGS) -o $@ $^

$(OUT)/stub.img: $(OUT)/stub.elf
	$(OBJCOPY) -O binary $< $@
ifneq ($(strip $(DTB)),)
	python3 $(CURDIR)/set-dtb-offset.py $< $@ $(LOAD_ADDR)
endif

.PHONY: all
