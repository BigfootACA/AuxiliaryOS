target-user-calculator-core += $(O)/user/calculator/model.c.o
target-user-calculator-core += $(O)/user/calculator/keyboard.c.o
target-user-calculator-core += $(O)/user/calculator/layout.c.o
target-user-calculator-core += $(O)/user/calculator/render.c.o
target-user-calculator-core += $(O)/user/calculator/input.c.o
target-user-calculator-core += $(O)/user/calculator/application.c.o
target-user-calculator-core += $(O)/user/calculator/accessibility.c.o

target-flags-user-calculator += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src

target-user-calculator += $(O)/user/calculator/lvgl-main.c.o
target-user-calculator += $(O)/user/calculator/model.c.o
target-user-calculator += $(O)/user/calculator/keyboard.c.o
target-user-calculator += $(O)/user/libgui.so
target-user-calculator += $(O)/user/liblvgl.so

$(O)/user/calculator.elf: $(target-user-calculator)
target-user += $(O)/user/calculator.stripped.elf

target-user-calculator-selftest += $(O)/user/calculator/tests/selftest.c.o
target-user-calculator-selftest += $(O)/user/gui/tests/window-fake.c.o
target-user-calculator-selftest += $(target-user-calculator-core)
target-user-calculator-selftest += $(O)/user/gui/builtin.a

$(O)/user/calculator-selftest.elf: $(target-user-calculator-selftest)

calculator-selftest: $(O)/user/calculator-selftest.elf
.PHONY: calculator-selftest
