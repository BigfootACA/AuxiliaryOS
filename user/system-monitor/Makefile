target-user-system-monitor-core += $(O)/user/system-monitor/model.c.o
target-user-system-monitor-core += $(O)/user/system-monitor/storage.c.o
target-user-system-monitor-core += $(O)/user/system-monitor/backend-proc.c.o
target-user-system-monitor-core += $(O)/user/system-monitor/ui.c.o
target-user-system-monitor-core += $(O)/user/system-monitor/drawing.c.o

target-flags-user-system-monitor += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src

target-user-system-monitor += $(O)/user/system-monitor/main.c.o
target-user-system-monitor += $(target-user-system-monitor-core)
target-user-system-monitor += $(O)/user/libgui.so
target-user-system-monitor += $(O)/user/liblvgl.so

$(O)/user/system-monitor.elf: $(target-user-system-monitor)
target-user += $(O)/user/system-monitor.stripped.elf

target-user-system-monitor-selftest += $(O)/user/system-monitor/tests/selftest.c.o
target-user-system-monitor-selftest += $(O)/user/gui/tests/window-fake.c.o
target-user-system-monitor-selftest += $(target-user-system-monitor-core)
target-user-system-monitor-selftest += $(O)/user/libgui.so
target-user-system-monitor-selftest += $(O)/user/liblvgl.so

$(O)/user/system-monitor-selftest.elf: $(target-user-system-monitor-selftest)

system-monitor-selftest: $(O)/user/system-monitor-selftest.elf
.PHONY: system-monitor-selftest
