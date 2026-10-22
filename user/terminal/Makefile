target-user-terminal-core += $(O)/user/terminal/screen.c.o
target-user-terminal-core += $(O)/user/terminal/selection.c.o
target-user-terminal-core += $(O)/user/terminal/clipboard.c.o
target-user-terminal-core += $(O)/user/terminal/search.c.o
target-user-terminal-core += $(O)/user/terminal/keyboard.c.o
target-user-terminal-core += $(O)/user/terminal/pointer.c.o
target-user-terminal-core += $(O)/user/terminal/backend-posix.c.o
target-user-terminal-core += $(O)/user/terminal/application.c.o
target-user-terminal-core += $(O)/user/terminal/accessibility.c.o

target-flags-user-terminal-lvgl-main.c.o += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src

# The window is LVGL's: the screen model and the pseudo-terminal come from the
# core, and no canvas archive whose copies would take over libgui.so's own calls.
target-user-terminal += $(O)/user/terminal/lvgl-main.c.o
target-user-terminal += $(target-user-terminal-core)

$(O)/user/terminal.elf: \
	$(target-user-terminal) \
	$(O)/user/libgui.so \
	$(O)/user/liblvgl.so
target-user += $(O)/user/terminal.stripped.elf

# The canvas front end is what the selftest drives through its mock window.
target-user-terminal-selftest += $(O)/user/terminal/tests/selftest.c.o
target-user-terminal-selftest += $(O)/user/gui/tests/window-fake.c.o
target-user-terminal-selftest += $(target-user-terminal-core)
target-user-terminal-selftest += $(O)/user/terminal/window.c.o
target-user-terminal-selftest += $(O)/user/gui/builtin.a
target-user-terminal-selftest += $(O)/user/liblvgl.so

$(O)/user/terminal-selftest.elf: $(target-user-terminal-selftest)

terminal-selftest: $(O)/user/terminal-selftest.elf
.PHONY: terminal-selftest
