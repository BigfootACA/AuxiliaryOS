target-user-boot-linux-core += $(O)/user/boot-linux/boot.c.o
target-user-boot-linux-core += $(O)/user/boot-linux/config.c.o
target-user-boot-linux-core += $(O)/user/boot-linux/checks.c.o
target-user-boot-linux-core += $(O)/user/boot-linux/ui.c.o

target-user-boot-linux-kexec += $(O)/user/ktools/kexec-raw.c.o
target-user-boot-linux-kexec += $(O)/user/ktools/kexec-buffer.c.o
ifeq ($(ARCH),arm64)
target-user-boot-linux-kexec += $(O)/user/ktools/kexec-purgatory.S.o
endif
target-user-boot-linux-kexec += $(boot-fdt-user-libs)

target-flags-user-boot-linux += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src

target-user-boot-linux += $(O)/user/boot-linux/main.c.o
target-user-boot-linux += $(target-user-boot-linux-core)
target-user-boot-linux += $(O)/user/gui/desktop-entry.c.o
target-user-boot-linux += $(O)/user/app-title.c.o
target-user-boot-linux += $(O)/user/libgui.so
target-user-boot-linux += $(O)/user/liblvgl.so
target-user-boot-linux += $(target-user-boot-linux-kexec)

$(O)/user/boot-linux.elf: $(target-user-boot-linux)
target-user += $(O)/user/boot-linux.stripped.elf

target-user-boot-linux-selftest += $(O)/user/boot-linux/tests/selftest.c.o
target-user-boot-linux-selftest += $(O)/user/boot-linux/boot.c.o
target-user-boot-linux-selftest += $(O)/user/boot-linux/config.c.o
target-user-boot-linux-selftest += $(O)/user/boot-linux/checks.c.o
target-user-boot-linux-selftest += $(target-user-boot-linux-kexec)

$(O)/user/boot-linux-selftest.elf: $(target-user-boot-linux-selftest)

boot-linux-selftest: $(O)/user/boot-linux-selftest.elf
.PHONY: boot-linux-selftest
