target-flags-user-desktop-shell += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src \
	-I$(TOPDIR)/libs/mxml

target-user-desktop-shell += $(O)/user/desktop-shell/lvgl-main.c.o
target-user-desktop-shell += $(O)/user/desktop-shell/search-query.c.o
target-user-desktop-shell += $(O)/user/desktop-shell/axis-navigation.c.o
target-user-desktop-shell += $(O)/user/desktop-shell/notification-store.c.o
target-user-desktop-shell += $(O)/user/desktop-shell/input-options.c.o
target-user-desktop-shell += $(O)/user/desktop-shell/touchpad.c.o
target-user-desktop-shell += $(O)/user/desktop-shell/desktop-list.c.o
target-user-desktop-shell += $(O)/user/desktop-shell/desktop-tabs.c.o
target-user-desktop-shell += $(O)/user/desktop-shell/desktop-shortcuts.c.o
target-user-desktop-shell += $(O)/user/desktop-shell/keyboard-grid.c.o
target-user-desktop-shell += $(O)/user/desktop-shell/controller-keyboard.c.o
target-user-desktop-shell += $(O)/user/desktop-shell/production-accessibility.c.o
target-user-desktop-shell += $(O)/user/desktop-shell/launcher-apps.c.o
target-user-desktop-shell += $(O)/user/desktop-shell/launcher-page.c.o
target-user-desktop-shell += $(O)/user/desktop-shell/icons.c.o
target-user-desktop-shell += $(O)/user/desktop-shell/backoff.c.o
target-user-desktop-shell += $(O)/user/desktop-shell/wallpaper.c.o
target-user-desktop-shell += $(O)/user/desktop-shell/battery.c.o
target-user-desktop-shell += $(O)/user/desktop-shell/network.c.o
target-user-desktop-shell += $(O)/user/desktop-shell/app-principal.c.o
target-user-desktop-shell += $(O)/user/desktop-shell/mobile-history.c.o
target-user-desktop-shell += $(O)/user/desktop-shell/task-preview.c.o
target-user-desktop-shell += $(O)/user/desktop-shell/taskbar.c.o
target-user-desktop-shell += $(O)/user/desktop-shell/lock.c.o
target-user-desktop-shell += $(O)/user/desktop-shell/session-menu.c.o
target-user-desktop-shell += $(O)/user/desktop-shell/ime-host.c.o
target-user-desktop-shell += $(O)/user/desktop-shell/handheld-shell.c.o
target-user-desktop-shell += $(O)/user/notification/protocol.c.o
target-user-desktop-shell += $(O)/user/notification/client.c.o
target-user-desktop-shell += $(O)/user/app-launcher/builtin.a
target-user-desktop-shell += $(O)/user/libgui.so
target-user-desktop-shell += $(O)/user/liblvgl.so
target-user-desktop-shell += $(O)/user/libmxml.so
target-user-desktop-shell += $(O)/user/libmime.so

target-flags-user-desktop-shell-icons.c.o += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src

target-flags-user-desktop-shell-wallpaper.c.o += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src

target-flags-user-desktop-shell-lock.c.o += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src

target-flags-user-desktop-shell-session-menu.c.o += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src

target-flags-user-desktop-shell-ime-host.c.o += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src

$(O)/user/desktop-shell.elf: $(target-user-desktop-shell)

# The shell's own window is LVGL's; this tests the layout and registry modules it draws from.
target-user-desktop-shell-selftest += $(O)/user/desktop-shell/tests/selftest.c.o
target-user-desktop-shell-selftest += $(O)/user/desktop-shell/axis-navigation.c.o
target-user-desktop-shell-selftest += $(O)/user/desktop-shell/input-options.c.o
target-user-desktop-shell-selftest += $(O)/user/desktop-shell/touchpad.c.o
target-user-desktop-shell-selftest += $(O)/user/desktop-shell/desktop-list.c.o
target-user-desktop-shell-selftest += $(O)/user/desktop-shell/desktop-tabs.c.o
target-user-desktop-shell-selftest += $(O)/user/desktop-shell/desktop-shortcuts.c.o
target-user-desktop-shell-selftest += $(O)/user/desktop-shell/keyboard-grid.c.o
target-user-desktop-shell-selftest += $(O)/user/desktop-shell/controller-keyboard.c.o
target-user-desktop-shell-selftest += $(O)/user/desktop-shell/ime-host.c.o
target-user-desktop-shell-selftest += $(O)/user/desktop-shell/launcher-apps.c.o
target-user-desktop-shell-selftest += $(O)/user/desktop-shell/launcher-page.c.o
target-user-desktop-shell-selftest += $(O)/user/desktop-shell/taskbar.c.o
target-user-desktop-shell-selftest += $(O)/user/app-launcher/builtin.a
target-user-desktop-shell-selftest += $(O)/user/libgui.so
target-user-desktop-shell-selftest += $(O)/user/liblvgl.so
target-user-desktop-shell-selftest += $(O)/user/libmxml.so
target-user-desktop-shell-selftest += $(O)/user/libmime.so

target-flags-user-desktop-shell-tests-selftest.c.o += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src \
	-I$(TOPDIR)/libs/mxml

$(O)/user/desktop-shell-selftest.elf: $(target-user-desktop-shell-selftest)

desktop-shell-selftest: $(O)/user/desktop-shell-selftest.elf
.PHONY: desktop-shell-selftest

target-user-desktop-shell-production-accessibility-selftest += \
	$(O)/user/desktop-shell/tests/production-accessibility-selftest.c.o
target-user-desktop-shell-production-accessibility-selftest += \
	$(O)/user/desktop-shell/production-accessibility.c.o
target-user-desktop-shell-production-accessibility-selftest += \
	$(O)/user/libgui.so
target-user-desktop-shell-production-accessibility-selftest += \
	$(O)/user/liblvgl.so

$(O)/user/desktop-shell-production-accessibility-selftest.elf: \
	$(target-user-desktop-shell-production-accessibility-selftest)

desktop-shell-production-accessibility-selftest: \
	$(O)/user/desktop-shell-production-accessibility-selftest.elf
.PHONY: desktop-shell-production-accessibility-selftest

target-user-desktop-shell-notification-selftest += \
	$(O)/user/desktop-shell/tests/notification-store-selftest.c.o
target-user-desktop-shell-notification-selftest += \
	$(O)/user/desktop-shell/notification-store.c.o

$(O)/user/desktop-shell-notification-selftest.elf: \
	$(target-user-desktop-shell-notification-selftest)

desktop-shell-notification-selftest: \
	$(O)/user/desktop-shell-notification-selftest.elf
.PHONY: desktop-shell-notification-selftest

target-user-desktop-shell-battery-selftest += \
	$(O)/user/desktop-shell/tests/battery-selftest.c.o
target-user-desktop-shell-battery-selftest += \
	$(O)/user/desktop-shell/battery.c.o

$(O)/user/desktop-shell-battery-selftest.elf: \
	$(target-user-desktop-shell-battery-selftest)

desktop-shell-battery-selftest: \
	$(O)/user/desktop-shell-battery-selftest.elf
.PHONY: desktop-shell-battery-selftest

target-user-desktop-shell-network-selftest += \
	$(O)/user/desktop-shell/tests/network-selftest.c.o
target-user-desktop-shell-network-selftest += \
	$(O)/user/desktop-shell/network.c.o

$(O)/user/desktop-shell-network-selftest.elf: \
	$(target-user-desktop-shell-network-selftest)

desktop-shell-network-selftest: \
	$(O)/user/desktop-shell-network-selftest.elf
.PHONY: desktop-shell-network-selftest

target-user-desktop-shell-wallpaper-selftest += \
	$(O)/user/desktop-shell/tests/wallpaper-selftest.c.o
target-user-desktop-shell-wallpaper-selftest += \
	$(O)/user/desktop-shell/wallpaper.c.o
target-user-desktop-shell-wallpaper-selftest += \
	$(O)/user/gui/shell-prefs.c.o
target-user-desktop-shell-wallpaper-selftest += \
	$(O)/user/libgui.so
target-user-desktop-shell-wallpaper-selftest += \
	$(O)/user/libconf.so

target-flags-user-desktop-shell-tests-wallpaper-selftest.c.o += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src

$(O)/user/desktop-shell-wallpaper-selftest.elf: \
	$(target-user-desktop-shell-wallpaper-selftest)

desktop-shell-wallpaper-selftest: \
	$(O)/user/desktop-shell-wallpaper-selftest.elf
.PHONY: desktop-shell-wallpaper-selftest

target-user-desktop-shell-mobile-history-selftest += \
	$(O)/user/desktop-shell/tests/mobile-history-selftest.c.o
target-user-desktop-shell-mobile-history-selftest += \
	$(O)/user/desktop-shell/mobile-history.c.o

$(O)/user/desktop-shell-mobile-history-selftest.elf: \
	$(target-user-desktop-shell-mobile-history-selftest)

desktop-shell-mobile-history-selftest: \
	$(O)/user/desktop-shell-mobile-history-selftest.elf
.PHONY: desktop-shell-mobile-history-selftest

target-user-desktop-shell-task-preview-selftest += \
	$(O)/user/desktop-shell/tests/task-preview-selftest.c.o
target-user-desktop-shell-task-preview-selftest += \
	$(O)/user/desktop-shell/task-preview.c.o

$(O)/user/desktop-shell-task-preview-selftest.elf: \
	$(target-user-desktop-shell-task-preview-selftest)

desktop-shell-task-preview-selftest: \
	$(O)/user/desktop-shell-task-preview-selftest.elf
.PHONY: desktop-shell-task-preview-selftest

target-user-desktop-shell-taskbar-selftest += \
	$(O)/user/desktop-shell/tests/taskbar-selftest.c.o
target-user-desktop-shell-taskbar-selftest += \
	$(O)/user/desktop-shell/taskbar.c.o
target-user-desktop-shell-taskbar-selftest += \
	$(O)/user/desktop-shell/launcher-apps.c.o
target-user-desktop-shell-taskbar-selftest += \
	$(O)/user/desktop-shell/launcher-page.c.o
target-user-desktop-shell-taskbar-selftest += \
	$(O)/user/gui/desktop-entry.c.o
target-user-desktop-shell-taskbar-selftest += \
	$(O)/user/libgui.so
target-user-desktop-shell-taskbar-selftest += \
	$(O)/user/liblvgl.so
target-user-desktop-shell-taskbar-selftest += \
	$(O)/user/libmxml.so
target-user-desktop-shell-taskbar-selftest += \
	$(O)/user/libmime.so

$(O)/user/desktop-shell-taskbar-selftest.elf: \
	$(target-user-desktop-shell-taskbar-selftest)

desktop-shell-taskbar-selftest: \
	$(O)/user/desktop-shell-taskbar-selftest.elf
.PHONY: desktop-shell-taskbar-selftest

target-user-desktop-shell-handheld-selftest += \
	$(O)/user/desktop-shell/tests/handheld-selftest.c.o \
	$(O)/user/desktop-shell/handheld-shell.c.o

$(O)/user/desktop-shell-handheld-selftest.elf: \
	$(target-user-desktop-shell-handheld-selftest)

target-user += $(O)/user/desktop-shell-handheld-selftest.stripped.elf

desktop-shell-handheld-selftest: \
	$(O)/user/desktop-shell-handheld-selftest.elf
.PHONY: desktop-shell-handheld-selftest
