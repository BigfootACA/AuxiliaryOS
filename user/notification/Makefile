target-user-notification-core += $(O)/user/notification/protocol.c.o
target-user-notification-core += $(O)/user/notification/model.c.o
target-user-notification-core += $(O)/user/notification/client.c.o

target-user-libnotification += $(target-user-notification-core)
$(O)/user/libnotification.a: $(target-user-libnotification)
	@mkdir -p $(@D)
	@echo "  AR      $$(realpath --relative-to=$(O) $@)"
	@rm -f $@
	@$(AR) rcs $@ $(filter %.o,$^)

$(O)/user/libnotification.so: $(target-user-libnotification) $(O)/user/libc.so
target-flags-user-libnotification.so += -Wl,-soname,libnotification.so
target-user += $(O)/user/libnotification.stripped.so

target-flags-user-notification += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src

# The cards are LVGL's, read to the screen reader by the window's own bridge.
target-user-notification-ui += $(target-user-notification-core)
target-user-notification-ui += $(O)/user/notification/daemon.c.o
target-user-notification-ui += $(O)/user/notification/daemon-storage.c.o
target-user-notification-ui += $(O)/user/notification/window.c.o
target-user-notification-ui += $(O)/user/desktop-shell/icons.c.o
target-user-notification-ui += $(O)/user/desktop-shell/icons.S.o

target-user-notification-daemon += $(O)/user/notification/daemon-main.c.o
target-user-notification-daemon += $(target-user-notification-ui)
target-user-notification-daemon += $(O)/user/libgui.so
target-user-notification-daemon += $(O)/user/liblvgl.so
target-user-notification-daemon += $(O)/user/libconf.so

$(O)/user/notificationd.elf: $(target-user-notification-daemon)

target-user-notify-send += $(O)/user/notification/notify-send.c.o
target-user-notify-send += $(target-user-notification-core)

$(O)/user/notify-send.elf: $(target-user-notify-send)

target-user-notification-selftest += $(O)/user/notification/tests/selftest.c.o
target-user-notification-selftest += $(O)/user/gui/tests/window-fake.c.o
target-user-notification-selftest += $(target-user-notification-ui)
target-user-notification-selftest += $(O)/user/libgui.so
target-user-notification-selftest += $(O)/user/liblvgl.so

$(O)/user/notification-selftest.elf: $(target-user-notification-selftest)

notification-selftest: $(O)/user/notification-selftest.elf
.PHONY: notification-selftest
