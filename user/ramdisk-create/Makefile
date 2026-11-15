target-user-ramdisk-create += $(O)/user/ramdisk-create/create.c.o
target-user-ramdisk-create += $(O)/user/ramdisk-create/ui.c.o
target-user-ramdisk-create += $(O)/user/ramdisk-create/main.c.o
target-user-ramdisk-create += $(O)/user/gui/desktop-entry.c.o
target-user-ramdisk-create += $(O)/user/app-title.c.o
target-user-ramdisk-create += $(O)/user/libgui.so
target-user-ramdisk-create += $(O)/user/liblvgl.so

target-flags-user-ramdisk-create += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src

$(O)/user/ramdisk-create.elf: $(target-user-ramdisk-create)
target-user += $(O)/user/ramdisk-create.stripped.elf

target-user-ramdisk-create-selftest += \
	$(O)/user/ramdisk-create/tests/selftest.c.o
target-user-ramdisk-create-selftest += $(O)/user/ramdisk-create/create.c.o
target-user-ramdisk-create-selftest += $(O)/user/ramdisk-create/ui.c.o
target-user-ramdisk-create-selftest += $(O)/user/gui/tests/window-fake.c.o
target-user-ramdisk-create-selftest += $(O)/user/libgui.so
target-user-ramdisk-create-selftest += $(O)/user/liblvgl.so
$(O)/user/ramdisk-create-selftest.elf: $(target-user-ramdisk-create-selftest)

ramdisk-create-selftest: $(O)/user/ramdisk-create-selftest.elf
.PHONY: ramdisk-create-selftest
