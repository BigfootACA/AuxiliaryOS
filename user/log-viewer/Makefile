target-user-log-viewer-core += $(O)/user/log-viewer/model.c.o
target-user-log-viewer-core += $(O)/user/log-viewer/page.c.o
target-user-log-viewer-core += $(O)/user/log-viewer/settings.c.o
target-user-log-viewer-core += $(O)/user/log-viewer/ui.c.o

target-flags-user-log-viewer += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src

target-user-log-viewer += $(O)/user/log-viewer/main.c.o
target-user-log-viewer += $(O)/user/log-viewer/options.c.o
target-user-log-viewer += $(target-user-log-viewer-core)
target-user-log-viewer += $(O)/user/libgui.so
target-user-log-viewer += $(O)/user/liblvgl.so
target-user-log-viewer += $(O)/user/libconf.so

$(O)/user/log-viewer.elf: $(target-user-log-viewer)
target-user += $(O)/user/log-viewer.stripped.elf

target-user-log-viewer-selftest += $(O)/user/log-viewer/tests/selftest.c.o
target-user-log-viewer-selftest += $(O)/user/gui/tests/window-fake.c.o
target-user-log-viewer-selftest += $(target-user-log-viewer-core)
target-user-log-viewer-selftest += $(O)/user/libgui.so
target-user-log-viewer-selftest += $(O)/user/liblvgl.so
target-user-log-viewer-selftest += $(O)/user/libconf.so

$(O)/user/log-viewer-selftest.elf: $(target-user-log-viewer-selftest)

log-viewer-selftest: $(O)/user/log-viewer-selftest.elf
.PHONY: log-viewer-selftest
