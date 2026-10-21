# Legacy toolkit objects remain for offline selftests only.
target-user-desktop-shell-core += $(O)/user/desktop-shell/model.c.o
target-user-desktop-shell-core += $(O)/user/desktop-shell/search-query.c.o
target-user-desktop-shell-core += $(O)/user/desktop-shell/axis-navigation.c.o
target-user-desktop-shell-core += $(O)/user/desktop-shell/layout.c.o
target-user-desktop-shell-core += $(O)/user/desktop-shell/render.c.o
target-user-desktop-shell-core += $(O)/user/desktop-shell/input.c.o
target-user-desktop-shell-core += $(O)/user/desktop-shell/accessibility.c.o
target-user-desktop-shell-core += $(O)/user/desktop-shell/desktop-list.c.o
target-user-desktop-shell-core += $(O)/user/desktop-shell/system.c.o
target-user-desktop-shell-core += $(O)/user/desktop-shell/launcher-page.c.o

target-flags-user-desktop-shell += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src

target-user-desktop-shell += $(O)/user/desktop-shell/lvgl-main.c.o
target-user-desktop-shell += $(O)/user/desktop-shell/search-query.c.o
target-user-desktop-shell += $(O)/user/desktop-shell/axis-navigation.c.o
target-user-desktop-shell += $(O)/user/desktop-shell/notification-store.c.o
target-user-desktop-shell += $(O)/user/desktop-shell/input-options.c.o
target-user-desktop-shell += $(O)/user/desktop-shell/desktop-list.c.o
target-user-desktop-shell += $(O)/user/desktop-shell/desktop-tabs.c.o
target-user-desktop-shell += $(O)/user/desktop-shell/desktop-shortcuts.c.o
target-user-desktop-shell += $(O)/user/desktop-shell/keyboard-grid.c.o
target-user-desktop-shell += $(O)/user/desktop-shell/production-accessibility.c.o
target-user-desktop-shell += $(O)/user/desktop-shell/launcher-apps.c.o
target-user-desktop-shell += $(O)/user/desktop-shell/launcher-page.c.o
target-user-desktop-shell += $(O)/user/desktop-shell/icons.c.o
target-user-desktop-shell += $(O)/user/desktop-shell/wallpaper.c.o
target-user-desktop-shell += $(O)/user/desktop-shell/battery.c.o
target-user-desktop-shell += $(O)/user/desktop-shell/mobile-history.c.o
target-user-desktop-shell += $(O)/user/desktop-shell/task-preview.c.o
target-user-desktop-shell += $(O)/user/desktop-shell/lock.c.o
target-user-desktop-shell += $(O)/user/desktop-shell/session-menu.c.o
target-user-desktop-shell += $(O)/user/desktop-shell/ime-host.c.o
target-user-desktop-shell += $(O)/user/notification/protocol.c.o
target-user-desktop-shell += $(O)/user/notification/transport.c.o
target-user-desktop-shell += $(O)/user/libgui.so
target-user-desktop-shell += $(O)/user/liblvgl.so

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
target-user += $(O)/user/desktop-shell.stripped.elf

target-user-desktop-shell-selftest += $(O)/user/desktop-shell/tests/selftest.c.o
target-user-desktop-shell-selftest += $(O)/user/desktop-shell/input-options.c.o
target-user-desktop-shell-selftest += $(O)/user/desktop-shell/desktop-tabs.c.o
target-user-desktop-shell-selftest += $(O)/user/desktop-shell/desktop-shortcuts.c.o
target-user-desktop-shell-selftest += $(O)/user/desktop-shell/keyboard-grid.c.o
target-user-desktop-shell-selftest += $(O)/user/desktop-shell/launcher-apps.c.o
target-user-desktop-shell-selftest += $(target-user-desktop-shell-core)
target-user-desktop-shell-selftest += $(O)/user/gui/builtin.a

$(O)/user/desktop-shell-selftest.elf: $(target-user-desktop-shell-selftest)

desktop-shell-selftest: $(O)/user/desktop-shell-selftest.elf
.PHONY: desktop-shell-selftest

target-user-desktop-shell-accessibility-selftest += \
	$(O)/user/desktop-shell/tests/accessibility-selftest.c.o
target-user-desktop-shell-accessibility-selftest += \
	$(target-user-desktop-shell-core)
# input.c translates keys through the grid, so the core needs it to link.
target-user-desktop-shell-accessibility-selftest += \
	$(O)/user/desktop-shell/keyboard-grid.c.o
target-user-desktop-shell-accessibility-selftest += $(O)/user/gui/builtin.a

$(O)/user/desktop-shell-accessibility-selftest.elf: \
	$(target-user-desktop-shell-accessibility-selftest)

desktop-shell-accessibility-selftest: \
	$(O)/user/desktop-shell-accessibility-selftest.elf
.PHONY: desktop-shell-accessibility-selftest

target-user-desktop-shell-production-accessibility-selftest += \
	$(O)/user/desktop-shell/tests/production-accessibility-selftest.c.o
target-user-desktop-shell-production-accessibility-selftest += \
	$(O)/user/desktop-shell/production-accessibility.c.o
target-user-desktop-shell-production-accessibility-selftest += \
	$(O)/user/gui/builtin.a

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

target-user-desktop-shell-wallpaper-selftest += \
	$(O)/user/desktop-shell/tests/wallpaper-selftest.c.o
target-user-desktop-shell-wallpaper-selftest += \
	$(O)/user/desktop-shell/wallpaper.c.o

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

target-user-desktop-shell-generic += $(O)/user/desktop-shell/main.c.o
target-user-desktop-shell-generic += $(O)/user/desktop-shell/input-options.c.o
target-user-desktop-shell-generic += $(O)/user/desktop-shell/output-list.c.o
target-user-desktop-shell-generic += $(target-user-desktop-shell-core)
target-user-desktop-shell-generic += $(O)/user/gui/builtin.a

$(O)/user/desktop-shell-generic.elf: $(target-user-desktop-shell-generic)

desktop-shell-generic: $(O)/user/desktop-shell-generic.elf
.PHONY: desktop-shell-generic

target-user-desktop-shell-output-list-selftest += \
	$(O)/user/desktop-shell/tests/output-list-selftest.c.o
target-user-desktop-shell-output-list-selftest += \
	$(O)/user/desktop-shell/output-list.c.o

$(O)/user/desktop-shell-output-list-selftest.elf: \
	$(target-user-desktop-shell-output-list-selftest)

desktop-shell-output-list-selftest: \
	$(O)/user/desktop-shell-output-list-selftest.elf
.PHONY: desktop-shell-output-list-selftest
