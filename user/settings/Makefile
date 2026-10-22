target-user-settings-core += $(O)/user/settings/model.c.o
target-user-settings-core += $(O)/user/settings/storage.c.o
target-user-settings-core += $(O)/user/settings/backend-posix.c.o
target-user-settings-core += $(O)/user/settings/preferences.c.o
target-user-settings-core += $(O)/user/settings/navigation.c.o
target-user-settings-core += $(O)/user/settings/render.c.o
target-user-settings-core += $(O)/user/settings/input.c.o
target-user-settings-core += $(O)/user/settings/application.c.o
target-user-settings-core += $(O)/user/settings/accessibility.c.o

target-flags-user-settings += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src

target-user-settings += $(O)/user/settings/lvgl-main.c.o
target-user-settings += $(O)/user/settings/model.c.o
target-user-settings += $(O)/user/settings/storage.c.o
target-user-settings += $(O)/user/settings/backend-posix.c.o
target-user-settings += $(O)/user/settings/preferences.c.o
target-user-settings += $(O)/user/settings/menu.c.o
target-user-settings += $(O)/user/settings/live-information.c.o
target-user-settings += $(O)/user/settings/datetime.c.o
target-user-settings += $(O)/user/libgui.so
target-user-settings += $(O)/user/liblvgl.so

$(O)/user/settings.elf: $(target-user-settings)
target-user += $(O)/user/settings.stripped.elf

target-user-settings-selftest += $(O)/user/settings/tests/selftest.c.o
target-user-settings-selftest += $(O)/user/gui/tests/window-fake.c.o
target-user-settings-selftest += $(target-user-settings-core)
target-user-settings-selftest += $(O)/user/settings/menu.c.o
target-user-settings-selftest += $(O)/user/settings/live-information.c.o
target-user-settings-selftest += $(O)/user/settings/datetime.c.o
target-user-settings-selftest += $(O)/user/gui/builtin.a

$(O)/user/settings-selftest.elf: $(target-user-settings-selftest)

settings-selftest: $(O)/user/settings-selftest.elf
.PHONY: settings-selftest
