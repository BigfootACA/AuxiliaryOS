target-flags-user-window-manager += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src

target-user-window-manager += $(O)/user/window-manager/main.c.o
target-user-window-manager += $(O)/user/window-manager/manager.c.o
target-user-window-manager += $(O)/user/window-manager/scene.c.o
target-user-window-manager += $(O)/user/window-manager/trust.c.o
target-user-window-manager += $(O)/user/window-manager/frame-state.c.o
target-user-window-manager += $(O)/user/window-manager/border-input.c.o
target-user-window-manager += $(O)/user/window-manager/gesture-input.c.o
target-user-window-manager += $(O)/user/window-manager/resize-preview.c.o
target-user-window-manager += $(O)/user/window-manager/snapshot.c.o
target-user-window-manager += $(O)/user/window-manager/tablet.c.o
target-user-window-manager += $(O)/user/window-manager/tv.c.o
target-user-window-manager += $(O)/user/window-manager/icon-pool.c.o
target-user-window-manager += $(O)/user/window-manager/kiosk-policy.c.o
target-user-window-manager += $(O)/user/atomic-write.c.o
target-user-window-manager += $(O)/user/libgui.so
target-user-window-manager += $(O)/user/libconf.so
target-user-window-manager += $(O)/user/liblvgl.so

$(O)/user/window-manager.elf: $(target-user-window-manager)


# PNG encoding comes from the lodepng built into liblvgl.
target-user-screenshot += $(O)/user/window-manager/screenshot.c.o
target-user-screenshot += $(O)/user/libgui.so
target-user-screenshot += $(O)/user/liblvgl.so

$(O)/user/screenshot.elf: $(target-user-screenshot)

target-user-window-manager-selftest += \
	$(O)/user/window-manager/tests/selftest.c.o
target-flags-user-window-manager-selftest += -Wl,--wrap=wm_state_open,--wrap=wm_state_close
target-flags-user-window-manager-selftest += -Wl,--wrap=aux_lv_window_create
target-flags-user-window-manager-selftest += -Wl,--wrap=shell_prefs_load,--wrap=shell_prefs_watch
target-user-window-manager-selftest += $(O)/user/window-manager/main.c.o
target-user-window-manager-selftest += \
	$(O)/user/window-manager/kiosk-policy.c.o
target-user-window-manager-selftest += $(O)/user/window-manager/tests/scene-ipc.c.o
target-user-window-manager-selftest += $(O)/user/gui/tests/window-fake.c.o
target-user-window-manager-selftest += $(O)/user/window-manager/manager.c.o
target-user-window-manager-selftest += $(O)/user/window-manager/tv.c.o
target-user-window-manager-selftest += $(O)/user/window-manager/scene.c.o
target-user-window-manager-selftest += $(O)/user/window-manager/trust.c.o
target-user-window-manager-selftest += $(O)/user/window-manager/frame-state.c.o
target-user-window-manager-selftest += $(O)/user/window-manager/border-input.c.o
target-user-window-manager-selftest += $(O)/user/window-manager/gesture-input.c.o
target-user-window-manager-selftest += $(O)/user/window-manager/resize-preview.c.o
target-user-window-manager-selftest += $(O)/user/window-manager/snapshot.c.o
target-user-window-manager-selftest += $(O)/user/window-manager/icon-pool.c.o
target-user-window-manager-selftest += $(O)/user/atomic-write.c.o
target-user-window-manager-selftest += $(O)/user/libgui.so
target-user-window-manager-selftest += $(O)/user/libconf.so
target-user-window-manager-selftest += $(O)/user/liblvgl.so
