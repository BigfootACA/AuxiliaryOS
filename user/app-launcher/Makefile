target-user-app-launcher += $(O)/user/app-launcher/association.c.o
target-user-app-launcher += $(O)/user/app-launcher/posix-backend.c.o
target-user-app-launcher += $(O)/user/app-launcher/registry.c.o
target-user-app-launcher += $(O)/user/app-launcher/intent.c.o
target-user-app-launcher += $(O)/user/gui/desktop-entry.c.o

target-flags-user-app-launcher-registry.c.o += -I$(TOPDIR)/libs/mxml
target-flags-user-app-launcher-main.c.o += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src

$(O)/user/app-launcher/builtin.a: $(target-user-app-launcher)

target-user-open += $(O)/user/app-launcher/main.c.o
target-user-open += $(O)/user/app-launcher/builtin.a
$(O)/user/open.elf: $(target-user-open) $(O)/user/app-launcher/builtin.a \
	$(O)/user/libgui.so $(O)/user/liblvgl.so $(O)/user/libmxml.so $(O)/user/libmime.so

target-user-app-registry += $(O)/user/app-registry/main.c.o
target-user-app-registry += $(O)/user/app-launcher/builtin.a
$(O)/user/app-registry.elf: $(target-user-app-registry) \
	$(O)/user/libmxml.so $(O)/user/libmime.so

target-user-app-launcher-selftest += $(O)/user/app-launcher/tests/selftest.c.o
$(O)/user/app-launcher-selftest.elf: \
	$(target-user-app-launcher-selftest) \
	$(O)/user/app-launcher/builtin.a $(O)/user/libmxml.so $(O)/user/libmime.so

app-launcher-selftest: $(O)/user/app-launcher-selftest.elf
.PHONY: app-launcher-selftest

target-user-ff-launch-entry += $(O)/user/desktopd/tests/ff-launch-entry.c.o
target-user-ff-launch-entry += $(O)/user/desktopd/start-activity.c.o
target-user-ff-launch-entry += $(O)/user/desktopd/activity-bus.c.o
$(O)/user/ff-launch-entry.elf: $(target-user-ff-launch-entry) \
	$(O)/user/app-launcher/builtin.a $(O)/user/libmxml.so $(O)/user/libmime.so
ff-launch-entry: $(O)/user/ff-launch-entry.elf
.PHONY: ff-launch-entry
