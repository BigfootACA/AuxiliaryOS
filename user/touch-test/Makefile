target-user-touch-test-core += $(O)/user/touch-test/ui.c.o

target-flags-user-touch-test += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src

target-user-touch-test += $(O)/user/touch-test/main.c.o
target-user-touch-test += $(target-user-touch-test-core)
target-user-touch-test += $(O)/user/libgui.so
target-user-touch-test += $(O)/user/liblvgl.so

$(O)/user/touch-test.elf: $(target-user-touch-test)
target-user += $(O)/user/touch-test.stripped.elf

target-user-touch-test-selftest += $(O)/user/touch-test/tests/selftest.c.o
target-user-touch-test-selftest += $(O)/user/gui/tests/window-fake.c.o
target-user-touch-test-selftest += $(target-user-touch-test-core)
target-user-touch-test-selftest += $(O)/user/libgui.so
target-user-touch-test-selftest += $(O)/user/liblvgl.so

$(O)/user/touch-test-selftest.elf: $(target-user-touch-test-selftest)

touch-test-selftest: $(O)/user/touch-test-selftest.elf
.PHONY: touch-test-selftest

target-user-touch-test-benchmark += $(O)/user/touch-test/tests/benchmark.c.o
target-user-touch-test-benchmark += $(O)/user/gui/tests/window-fake.c.o
target-user-touch-test-benchmark += $(target-user-touch-test-core)
target-user-touch-test-benchmark += $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/touch-test-benchmark.elf: $(target-user-touch-test-benchmark)
touch-test-benchmark: $(O)/user/touch-test-benchmark.elf
.PHONY: touch-test-benchmark
