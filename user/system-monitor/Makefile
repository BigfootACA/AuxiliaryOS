target-user-system-monitor-core += $(O)/user/system-monitor/model.c.o
target-user-system-monitor-core += $(O)/user/system-monitor/storage.c.o
target-user-system-monitor-core += $(O)/user/system-monitor/backend-proc.c.o
target-user-system-monitor-core += $(O)/user/system-monitor/render-cache.c.o
target-user-system-monitor-core += $(O)/user/system-monitor/render.c.o
target-user-system-monitor-core += $(O)/user/system-monitor/input.c.o
target-user-system-monitor-core += $(O)/user/system-monitor/application.c.o
target-user-system-monitor-core += $(O)/user/system-monitor/accessibility.c.o

target-flags-user-system-monitor-lvgl-main.c.o += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src

# The window is LVGL's: only the model and its backend come from the core,
# and no canvas archive whose copies would take over libgui.so's own calls.
target-user-system-monitor += $(O)/user/system-monitor/lvgl-main.c.o
target-user-system-monitor += $(O)/user/system-monitor/model.c.o
target-user-system-monitor += $(O)/user/system-monitor/storage.c.o
target-user-system-monitor += $(O)/user/system-monitor/backend-proc.c.o
target-user-system-monitor += $(O)/user/libgui.so
target-user-system-monitor += $(O)/user/liblvgl.so

$(O)/user/system-monitor.elf: $(target-user-system-monitor)
target-user += $(O)/user/system-monitor.stripped.elf

target-user-system-monitor-selftest += $(O)/user/system-monitor/tests/selftest.c.o
target-user-system-monitor-selftest += $(O)/user/gui/tests/window-fake.c.o
target-user-system-monitor-selftest += $(target-user-system-monitor-core)
target-user-system-monitor-selftest += $(O)/user/gui/builtin.a

$(O)/user/system-monitor-selftest.elf: $(target-user-system-monitor-selftest)

system-monitor-selftest: $(O)/user/system-monitor-selftest.elf
.PHONY: system-monitor-selftest
