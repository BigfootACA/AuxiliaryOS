target-user-calculator-core += $(O)/user/calculator/model.c.o
target-user-calculator-core += $(O)/user/calculator/keyboard.c.o
target-user-calculator-core += $(O)/user/calculator/ui.c.o
target-user-calculator-script += $(O)/user/calculator/script.c.o
target-user-calculator-script += $(O)/user/calculator/assets.S.o

$(O)/user/calculator/assets.S.o: $(TOPDIR)/user/calculator/calculator.xml \
	$(TOPDIR)/user/calculator/calculator.css $(TOPDIR)/user/calculator/calculator.lua
$(O)/user/ktests/obj/user/calculator/assets.S.o: \
	$(TOPDIR)/user/calculator/calculator.xml \
	$(TOPDIR)/user/calculator/calculator.css $(TOPDIR)/user/calculator/calculator.lua

target-flags-user-calculator += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src

target-user-calculator += $(O)/user/calculator/main.c.o
target-user-calculator += $(O)/user/calculator/keyboard.c.o
target-user-calculator += $(target-user-calculator-script)
target-user-calculator += $(O)/user/libguiscript.so $(O)/user/libscript.so
target-user-calculator += $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/calculator.elf: $(target-user-calculator)
target-user += $(O)/user/calculator.stripped.elf

target-user-calculator-selftest += $(O)/user/calculator/tests/selftest.c.o
target-user-calculator-selftest += $(O)/user/gui/tests/window-fake.c.o
target-user-calculator-selftest += $(target-user-calculator-core)
target-user-calculator-selftest += $(target-user-calculator-script)
target-user-calculator-selftest += $(O)/user/libguiscript.so $(O)/user/libscript.so
target-user-calculator-selftest += $(O)/user/libgui.so
target-user-calculator-selftest += $(O)/user/liblvgl.so

$(O)/user/calculator-selftest.elf: $(target-user-calculator-selftest)

target-flags-user-calculator-script += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src
target-flags-user-calculator-script.c.o += $(target-flags-user-calculator-script)

calculator-selftest: $(O)/user/calculator-selftest.elf
.PHONY: calculator-selftest
