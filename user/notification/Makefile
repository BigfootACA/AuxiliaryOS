target-user-notification-core += $(O)/user/notification/protocol.c.o
target-user-notification-core += $(O)/user/notification/model.c.o
target-user-notification-core += $(O)/user/notification/client.c.o

target-user-notification-ui += $(target-user-notification-core)
target-user-notification-ui += $(O)/user/notification/accessibility.c.o

target-flags-user-notification += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src

target-user-notification-daemon += $(O)/user/notification/daemon-main.c.o
target-user-notification-daemon += $(O)/user/notification/daemon.c.o
target-user-notification-daemon += $(O)/user/notification/daemon-storage.c.o
target-user-notification-daemon += $(O)/user/notification/window-lvgl.c.o
target-user-notification-daemon += $(O)/user/desktop-shell/icons.c.o
target-user-notification-daemon += $(target-user-notification-ui)
target-user-notification-daemon += $(O)/user/libgui.so
target-user-notification-daemon += $(O)/user/gui/accessibility.c.o
target-user-notification-daemon += $(O)/user/liblvgl.so

$(O)/user/notificationd.elf: $(target-user-notification-daemon)
target-user += $(O)/user/notificationd.stripped.elf

target-user-notify-send += $(O)/user/notification/notify-send.c.o
target-user-notify-send += $(target-user-notification-core)

$(O)/user/notify-send.elf: $(target-user-notify-send)
target-user += $(O)/user/notify-send.stripped.elf

target-user-notification-selftest += $(O)/user/notification/tests/selftest.c.o
target-user-notification-selftest += $(O)/user/gui/tests/window-fake.c.o
target-user-notification-selftest += $(O)/user/notification/daemon.c.o
target-user-notification-selftest += $(O)/user/notification/daemon-storage.c.o
target-user-notification-selftest += $(O)/user/notification/window.c.o
target-user-notification-selftest += $(target-user-notification-ui)
target-user-notification-selftest += $(O)/user/gui/builtin.a

$(O)/user/notification-selftest.elf: $(target-user-notification-selftest)

notification-selftest: $(O)/user/notification-selftest.elf
.PHONY: notification-selftest
