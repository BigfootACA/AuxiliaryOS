target-user-abootimg-core += $(O)/user/abootimg/image.c.o
target-user-abootimg-core += $(O)/user/abootimg/modern.c.o
target-user-abootimg-core += $(O)/user/abootimg/ui.c.o
target-user-abootimg-core += $(O)/user/atomic-write.c.o
target-user-abootimg-core += $(O)/libs/mbedtls/builtin.a
target-flags-user-abootimg-modern.c.o += $(mbedtls-user-flags)

target-flags-user-abootimg += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src

target-user-abootimg += $(O)/user/abootimg/main.c.o
target-user-abootimg += $(target-user-abootimg-core)
target-user-abootimg += $(O)/user/gui/desktop-entry.c.o
target-user-abootimg += $(O)/user/app-title.c.o
target-user-abootimg += $(O)/user/libgui.so
target-user-abootimg += $(O)/user/liblvgl.so

$(O)/user/abootimg.elf: $(target-user-abootimg)
target-user += $(O)/user/abootimg.stripped.elf

target-user-abootimg-selftest += $(O)/user/abootimg/tests/selftest.c.o
target-user-abootimg-selftest += $(O)/user/abootimg/image.c.o
target-user-abootimg-selftest += $(O)/user/abootimg/modern.c.o
target-user-abootimg-selftest += $(O)/libs/mbedtls/builtin.a
target-user-abootimg-selftest += $(O)/user/atomic-write.c.o

$(O)/user/abootimg-selftest.elf: $(target-user-abootimg-selftest)

abootimg-selftest: $(O)/user/abootimg-selftest.elf
.PHONY: abootimg-selftest
