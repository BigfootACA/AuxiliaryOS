target-user-pointer-test-core += $(O)/user/pointer-test/model.c.o
target-user-pointer-test-core += $(O)/user/pointer-test/drawing.c.o
target-user-pointer-test-core += $(O)/user/pointer-test/ui.c.o

target-flags-user-pointer-test += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src

target-user-pointer-test += $(O)/user/pointer-test/main.c.o
target-user-pointer-test += $(target-user-pointer-test-core)
target-user-pointer-test += $(O)/user/gui/desktop-entry.c.o
target-user-pointer-test += $(O)/user/app-title.c.o
target-user-pointer-test += $(O)/user/libgui.so
target-user-pointer-test += $(O)/user/liblvgl.so

$(O)/user/pointer-test.elf: $(target-user-pointer-test)
target-user += $(O)/user/pointer-test.stripped.elf

target-user-pointer-test-selftest += $(O)/user/pointer-test/tests/selftest.c.o
target-user-pointer-test-selftest += $(O)/user/pointer-test/model.c.o

$(O)/user/pointer-test-selftest.elf: $(target-user-pointer-test-selftest)

pointer-test-selftest: $(O)/user/pointer-test-selftest.elf
.PHONY: pointer-test-selftest
