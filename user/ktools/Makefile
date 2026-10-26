target-user-ktools += $(O)/user/ktools/main.c.o
target-user-ktools += $(O)/user/ktools/common.c.o
ifeq ($(CONFIG_MODULES),y)
target-user-ktools += $(O)/user/ktools/modules.c.o
endif
target-user-ktools += $(O)/user/ktools/kexec.c.o
target-user-ktools += $(O)/user/ktools/kexec-buffer.c.o
target-user-ktools += $(O)/user/ktools/kexec-raw.c.o
ifeq ($(ARCH),arm64)
target-user-ktools += $(O)/user/ktools/kexec-purgatory.S.o
endif
target-user-ktools += $(O)/user/ktools/block-common.c.o
target-user-ktools += $(O)/user/ktools/losetup.c.o
target-user-ktools += $(O)/user/ktools/lsblk.c.o
target-user-ktools += $(O)/user/ktools/lsscsi.c.o
target-user-ktools += $(O)/user/ktools/hexdump.c.o
target-user-ktools += $(O)/user/ktools/mmio.c.o
target-user-ktools += $(O)/user/ktools/i2c-common.c.o
target-user-ktools += $(O)/user/ktools/i2cdetect.c.o
target-user-ktools += $(O)/user/ktools/i2cdump.c.o
target-user-ktools += $(O)/user/ktools/i2cget.c.o
target-user-ktools += $(O)/user/ktools/i2cset.c.o
target-user-ktools += $(O)/user/ktools/i2ctransfer.c.o
target-user-ktools += $(O)/user/ktools/i2c-eeprog.c.o
target-user-ktools += $(O)/user/ktools/mtd-common.c.o
target-user-ktools += $(O)/user/ktools/flash-erase.c.o
target-user-ktools += $(O)/user/ktools/flashcp.c.o
target-user-ktools += $(O)/user/ktools/lsmtd.c.o
target-user-ktools += $(O)/user/ktools/mtd-debug.c.o
target-user-ktools += $(O)/user/ktools/mtdinfo.c.o
target-user-ktools += $(O)/user/ktools/mtdpart.c.o
target-user-ktools += $(O)/user/ktools/gpio-common.c.o
target-user-ktools += $(O)/user/ktools/gpio-info.c.o
target-user-ktools += $(O)/user/ktools/gpio-values.c.o
target-user-ktools += $(O)/user/ktools/gpio-events.c.o
target-user-ktools += $(O)/user/ktools/gpio-format.c.o
target-user-ktools += $(O)/user/ktools/gpio-legacy.c.o
target-user-ktools += $(O)/user/ktools/pci-common.c.o
target-user-ktools += $(O)/user/ktools/lspci.c.o
target-user-ktools += $(O)/user/ktools/setpci.c.o
target-user-ktools += $(O)/user/ktools/pcilmr.c.o
target-user-ktools += $(O)/user/ktools/usb-common.c.o
target-user-ktools += $(O)/user/ktools/usb-descriptors.c.o
target-user-ktools += $(O)/user/ktools/usb-tree.c.o
target-user-ktools += $(O)/user/ktools/usb-lsusb.c.o
target-user-ktools += $(O)/user/ktools/usb-devices.c.o
target-user-ktools += $(O)/user/ktools/usbhid-dump.c.o
target-user-ktools += $(O)/user/ktools/usbhid-stream.c.o
target-user-ktools += $(O)/user/ktools/usbreset.c.o
$(O)/user/ktools.elf: $(target-user-ktools) $(O)/libs/boot-fdt/builtin.a $(O)/libs/libfdt/builtin.a
target-user += $(O)/user/ktools.stripped.elf
