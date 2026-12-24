target-user-emulated-input-core += $(O)/user/emulated-input/client.c.o
target-user-emulated-input-core += $(O)/user/emulated-input/gesture.c.o
target-user-emulated-input-core += $(O)/user/emulated-input/keyboard.c.o
target-user-emulated-input-core += $(O)/user/emulated-input/keyboard-client.c.o
target-user-emulated-input-core += $(O)/user/emulated-input/model.c.o
target-user-emulated-input-core += $(O)/user/emulated-input/ui.c.o

target-flags-user-emulated-input += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src

target-user-emulated-input += $(O)/user/emulated-input/main.c.o
target-user-emulated-input += $(target-user-emulated-input-core)
target-user-emulated-input += $(O)/user/libgui.so
target-user-emulated-input += $(O)/user/liblvgl.so

$(O)/user/emulated-input.elf: $(target-user-emulated-input)
target-user += $(O)/user/emulated-input.stripped.elf

target-user-emulated-input-selftest += $(O)/user/emulated-input/tests/selftest.c.o
target-user-emulated-input-selftest += $(O)/user/gui/tests/window-fake.c.o
target-user-emulated-input-selftest += $(filter-out %/keyboard.c.o,$(target-user-emulated-input-core))
target-user-emulated-input-selftest += $(O)/user/ktests/obj/user/emulated-input/keyboard.c.o
target-user-emulated-input-selftest += $(O)/user/libgui.so
target-user-emulated-input-selftest += $(O)/user/liblvgl.so

$(O)/user/emulated-input-selftest.elf: $(target-user-emulated-input-selftest)
