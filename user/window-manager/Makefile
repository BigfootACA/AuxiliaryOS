target-flags-user-window-manager += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src

target-user-window-manager += $(O)/user/window-manager/main.c.o
target-user-window-manager += $(O)/user/window-manager/manager.c.o
target-user-window-manager += $(O)/user/window-manager/frame-state.c.o
target-user-window-manager += $(O)/user/window-manager/border-input.c.o
target-user-window-manager += $(O)/user/window-manager/resize-preview.c.o
target-user-window-manager += $(O)/user/window-manager/snapshot.c.o
target-user-window-manager += $(O)/user/window-manager/icon-pool.c.o
target-user-window-manager += $(O)/user/libgui.so
target-user-window-manager += $(O)/user/liblvgl.so

$(O)/user/window-manager.elf: $(target-user-window-manager)
target-user += $(O)/user/window-manager.stripped.elf

target-user-window-manager-selftest += \
	$(O)/user/window-manager/tests/selftest.c.o
target-user-window-manager-selftest += $(O)/user/window-manager/manager.c.o
target-user-window-manager-selftest += $(O)/user/window-manager/frame-state.c.o
target-user-window-manager-selftest += $(O)/user/window-manager/border-input.c.o
target-user-window-manager-selftest += $(O)/user/window-manager/resize-preview.c.o
target-user-window-manager-selftest += $(O)/user/window-manager/snapshot.c.o
target-user-window-manager-selftest += $(O)/user/window-manager/icon-pool.c.o
target-user-window-manager-selftest += $(O)/user/libgui.so
target-user-window-manager-selftest += $(O)/user/liblvgl.so

$(O)/user/window-manager-selftest.elf: \
	$(target-user-window-manager-selftest)

window-manager-selftest: $(O)/user/window-manager-selftest.elf
.PHONY: window-manager-selftest
