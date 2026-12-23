target-user-settings-core += $(O)/user/settings/model.c.o
target-user-settings-core += $(O)/user/settings/storage.c.o
target-user-settings-core += $(O)/user/settings/backend-posix.c.o
target-user-settings-core += $(O)/user/settings/preferences.c.o
target-user-settings-core += $(O)/user/settings/menu.c.o
target-user-settings-core += $(O)/user/settings/live-information.c.o
target-user-settings-core += $(O)/user/settings/datetime.c.o
target-user-settings-core += $(O)/user/settings/services.c.o
target-user-settings-core += $(O)/user/settings/backlight.c.o
target-user-settings-core += $(O)/user/settings/bluetooth.c.o
target-user-settings-core += $(O)/user/settings/errors.c.o
target-user-settings-core += $(O)/user/settings/vibration.c.o
target-user-settings-core += $(O)/user/settings/usb-gadget.c.o
target-user-settings-core += $(O)/user/settings/ui.c.o

target-flags-user-settings += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src

target-flags-user-settings-tests-selftest.c.o += \
	-DSETTINGS_KERNEL_ROOT=\"/system/settings-test\"
target-flags-user-settings-tests-services-selftest.c.o += \
	-DSETTINGS_KERNEL_ROOT=\"/system/settings-test\"

target-user-settings += $(O)/user/settings/main.c.o
target-user-settings += $(target-user-settings-core)
target-user-settings += $(O)/user/libconf.so
target-user-settings += $(O)/user/libgui.so
target-user-settings += $(O)/user/liblvgl.so
target-user-settings += $(O)/user/libnotification.so

$(O)/user/settings.elf: $(target-user-settings)
target-user += $(O)/user/settings.stripped.elf

target-user-settings-selftest += $(O)/user/settings/tests/selftest.c.o
target-user-settings-selftest += $(O)/user/gui/tests/window-fake.c.o
target-user-settings-selftest += $(O)/user/settings/pin-keys.c.o
target-user-settings-selftest += $(filter-out $(O)/user/settings/services.c.o,$(target-user-settings-core))
target-user-settings-selftest += \
	$(O)/user/settings/tests/services-selftest.c.o
target-user-settings-selftest += $(O)/user/libconf.so
target-user-settings-selftest += $(O)/user/libgui.so
target-user-settings-selftest += $(O)/user/liblvgl.so
target-user-settings-selftest += $(O)/user/libnotification.so

$(O)/user/settings-selftest.elf: $(target-user-settings-selftest)

settings-selftest: $(O)/user/settings-selftest.elf
.PHONY: settings-selftest

# The XML application's native library, included by its test.
target-flags-user-settings-tests-native-selftest.c.o += -I$(TOPDIR)/user -I$(TOPDIR)/user/settings
target-user-settings-native-selftest += $(O)/user/settings/tests/native-selftest.c.o
target-user-settings-native-selftest += $(filter-out $(O)/user/settings/ui.c.o,$(target-user-settings-core))
target-user-settings-native-selftest += $(O)/user/settings/pin-keys.c.o
target-user-settings-native-selftest += $(O)/user/libscript.so
target-user-settings-native-selftest += $(O)/user/libconf.so
target-user-settings-native-selftest += $(O)/user/libgui.so
target-user-settings-native-selftest += $(O)/user/liblvgl.so
target-user-settings-native-selftest += $(O)/user/libnotification.so

$(O)/user/settings-native-selftest.elf: $(target-user-settings-native-selftest)

settings-native-selftest: $(O)/user/settings-native-selftest.elf
.PHONY: settings-native-selftest
