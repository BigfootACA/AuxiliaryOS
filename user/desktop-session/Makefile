target-user-desktop-session-core += $(O)/user/desktop-session/options.c.o
target-user-desktop-session-core += $(O)/user/desktop-session/outputs.c.o
target-user-desktop-session-core += $(O)/user/desktop-session/launch.c.o
target-user-desktop-session-core += $(O)/user/desktop-session/supervisor.c.o
target-user-desktop-session-core += $(O)/user/desktop-session/saved-state.c.o
target-user-desktop-session-core += $(O)/user/desktop-session/multimon.c.o

target-user-desktop-session += $(O)/user/desktop-session/main.c.o
target-user-desktop-session += $(target-user-desktop-session-core)
target-user-desktop-session += $(O)/user/libgui.so

$(O)/user/desktop-session.elf: $(target-user-desktop-session) $(O)/user/libgui.so

target-user-desktop-session-selftest += $(O)/user/desktop-session/tests/selftest.c.o
target-user-desktop-session-selftest += $(O)/user/desktop-session/tests/output-selftest.c.o
target-user-desktop-session-selftest += $(O)/user/desktop-session/tests/multimon-selftest.c.o
target-user-desktop-session-selftest += $(target-user-desktop-session-core)
target-user-desktop-session-selftest += $(O)/user/gui/shell-prefs.c.o
target-user-desktop-session-selftest += $(O)/user/libconf.so

$(O)/user/desktop-session-selftest.elf: $(target-user-desktop-session-selftest) $(O)/user/libgui.so

target-user-desktop-output-gate += $(O)/user/desktop-session/tests/output-gate.c.o
$(O)/user/desktop-output-gate.elf: $(target-user-desktop-output-gate)

$(O)/user/activity-lifecycle-selftest.elf: $(O)/user/desktop-session/tests/activity-lifecycle.c.o $(O)/user/gui/tests/window-fake.c.o $(O)/user/libgui.so $(O)/user/liblvgl.so
target-flags-user-desktop-session-tests-activity-lifecycle.c.o += \
	-DLV_CONF_INCLUDE_SIMPLE -DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl -I$(TOPDIR)/libs/lvgl/src

$(O)/user/activity-compat-selftest.elf: $(O)/user/desktop-session/tests/activity-compat.c.o $(O)/user/libgui.so
$(O)/user/watch-ambient-shell-selftest.elf: $(O)/user/desktop-session/tests/watch-ambient-shell.c.o $(O)/user/libgui.so

desktop-session-selftest: $(O)/user/desktop-session-selftest.elf
.PHONY: desktop-session-selftest
