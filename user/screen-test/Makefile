target-user-screen-test-core += $(O)/user/screen-test/ui.c.o

target-flags-user-screen-test += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src

target-user-screen-test += $(O)/user/screen-test/main.c.o
target-user-screen-test += $(target-user-screen-test-core)
target-user-screen-test += $(O)/user/libgui.so
target-user-screen-test += $(O)/user/liblvgl.so

$(O)/user/screen-test.elf: $(target-user-screen-test)
target-user += $(O)/user/screen-test.stripped.elf

target-user-screen-test-selftest += $(O)/user/screen-test/tests/selftest.c.o
target-user-screen-test-selftest += $(O)/user/gui/tests/window-fake.c.o
target-user-screen-test-selftest += $(target-user-screen-test-core)
target-user-screen-test-selftest += $(O)/user/libgui.so
target-user-screen-test-selftest += $(O)/user/liblvgl.so

$(O)/user/screen-test-selftest.elf: $(target-user-screen-test-selftest)

screen-test-selftest: $(O)/user/screen-test-selftest.elf
.PHONY: screen-test-selftest
