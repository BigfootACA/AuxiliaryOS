target-user-terminal-core += $(O)/user/terminal/screen.c.o
target-user-terminal-core += $(O)/user/terminal/selection.c.o
target-user-terminal-core += $(O)/user/terminal/clipboard.c.o
target-user-terminal-core += $(O)/user/terminal/search.c.o
target-user-terminal-core += $(O)/user/terminal/keyboard.c.o
target-user-terminal-core += $(O)/user/terminal/pointer.c.o
target-user-terminal-core += $(O)/user/terminal/backend-posix.c.o
target-user-terminal-core += $(O)/user/terminal/serial.c.o
target-user-terminal-core += $(O)/user/terminal/application.c.o
target-user-terminal-core += $(O)/user/terminal/accessibility.c.o
target-user-terminal-core += $(O)/user/terminal/view.c.o
target-user-terminal-core += $(O)/user/terminal/ui.c.o

target-flags-user-terminal += \
	-I$(TOPDIR)/libs/libtsm/src/tsm \
	-isystem$(TOPDIR)/libs/libtsm/src/shared \
	-I$(TOPDIR)/libs/libtsm/external \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src

# The window is LVGL's: the screen model and the pseudo-terminal come from the
# core, and no canvas archive whose copies would take over libgui.so's own calls.
target-user-terminal += $(O)/user/terminal/main.c.o
target-user-terminal += $(target-user-terminal-core)

$(O)/user/terminal.elf: \
	$(O)/user/libtsm.so \
	$(target-user-terminal) \
	$(O)/user/libgui.so \
	$(O)/user/libconf.so \
	$(O)/user/liblvgl.so
target-user += $(O)/user/terminal.stripped.elf

# The selftest drives the LVGL window through a mock output and a mock pseudo-terminal.
target-user-terminal-selftest += $(O)/user/terminal/tests/selftest.c.o
target-user-terminal-selftest += $(O)/user/gui/tests/window-fake.c.o
target-user-terminal-selftest += $(target-user-terminal-core)

$(O)/user/terminal-selftest.elf: \
	$(O)/user/libtsm.so \
	$(target-user-terminal-selftest) \
	$(O)/user/libgui.so \
	$(O)/user/libconf.so \
	$(O)/user/liblvgl.so

terminal-selftest: $(O)/user/terminal-selftest.elf
.PHONY: terminal-selftest
