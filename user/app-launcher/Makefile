target-user-app-launcher += $(O)/user/app-launcher/association.c.o
target-user-app-launcher += $(O)/user/app-launcher/posix-backend.c.o
target-user-app-launcher += $(O)/user/app-launcher/mime.c.o
target-user-app-launcher += $(O)/user/app-launcher/registry.c.o

target-flags-user-app-launcher-mime.c.o += -I$(TOPDIR)/libs/mxml
target-flags-user-app-launcher-registry.c.o += -I$(TOPDIR)/libs/mxml
target-flags-user-app-launcher-main.c.o += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src

$(O)/user/app-launcher/builtin.a: $(target-user-app-launcher)

target-user-open += $(O)/user/app-launcher/main.c.o
$(O)/user/open.elf: $(target-user-open) $(O)/user/app-launcher/builtin.a \
	$(O)/user/libgui.so $(O)/user/liblvgl.so $(O)/user/libmxml.so
target-user += $(O)/user/open.stripped.elf

target-user-app-registry += $(O)/user/app-registry/main.c.o
$(O)/user/app-registry.elf: $(target-user-app-registry) \
	$(O)/user/app-launcher/builtin.a $(O)/user/libmxml.so
target-user += $(O)/user/app-registry.stripped.elf

target-user-app-launcher-selftest += $(O)/user/app-launcher/tests/selftest.c.o
$(O)/user/app-launcher-selftest.elf: \
	$(target-user-app-launcher-selftest) \
	$(O)/user/app-launcher/builtin.a $(O)/user/libmxml.so

app-launcher-selftest: $(O)/user/app-launcher-selftest.elf
.PHONY: app-launcher-selftest
