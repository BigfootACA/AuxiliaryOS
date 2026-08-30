target-user-terminal-core += $(O)/user/terminal/screen.c.o
target-user-terminal-core += $(O)/user/terminal/selection.c.o
target-user-terminal-core += $(O)/user/terminal/clipboard.c.o
target-user-terminal-core += $(O)/user/terminal/keyboard.c.o
target-user-terminal-core += $(O)/user/terminal/pointer.c.o
target-user-terminal-core += $(O)/user/terminal/backend-posix.c.o
target-user-terminal-core += $(O)/user/terminal/application.c.o
target-user-terminal-core += $(O)/user/terminal/accessibility.c.o

target-flags-user-terminal += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src

target-user-terminal += $(O)/user/terminal/lvgl-main.c.o
target-user-terminal += $(O)/user/libgui.so
target-user-terminal += $(O)/user/liblvgl.so

$(O)/user/terminal.elf: $(target-user-terminal)
target-user += $(O)/user/terminal.stripped.elf

target-user-terminal-selftest += $(O)/user/terminal/tests/selftest.c.o
target-user-terminal-selftest += $(target-user-terminal-core)
target-user-terminal-selftest += $(O)/user/gui/builtin.a

$(O)/user/terminal-selftest.elf: $(target-user-terminal-selftest)

terminal-selftest: $(O)/user/terminal-selftest.elf
.PHONY: terminal-selftest
