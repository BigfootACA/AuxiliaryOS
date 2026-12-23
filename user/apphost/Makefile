target-user-apphost += $(O)/user/apphost/main.c.o
target-user-apphost += $(O)/user/apphost/window.c.o
target-user-apphost += $(O)/user/pkgd/manifest.c.o
target-user-apphost += $(O)/user/pkgd/launch.c.o $(O)/user/pkgd/app-api.c.o
target-user-apphost += $(O)/user/pkgd/security.c.o
target-user-apphost += $(O)/user/gui/desktop-entry.c.o $(O)/user/gui/app-principal.c.o
target-user-apphost += $(O)/user/libguiscript.so $(O)/user/libscript.so
target-user-apphost += $(O)/user/libgui.so $(O)/user/liblvgl.so
target-user-apphost += $(O)/user/libcjson.so $(O)/libs/libzip/builtin.a
target-user-apphost += $(O)/user/libcompress.so
target-user-apphost += $(O)/user/libconf.so $(O)/user/libhttp/http.c.o
target-user-apphost += $(O)/libs/mbedtls/builtin.a
target-user-apphost += $(patsubst $(TOPDIR)/%.c,$(O)/%.c.o,$(sort $(wildcard $(TOPDIR)/libs/mxml/mxml-*.c)))

target-flags-user-apphost += -I$(TOPDIR)/include -I$(TOPDIR)/include/stdc \
	-I$(TOPDIR)/libs/mxml -I$(TOPDIR)/libs/cjson/upstream \
	-I$(TOPDIR)/libs/libzip -I$(TOPDIR)/libs/libzip/upstream/lib \
	-I$(TOPDIR)/libs/lvgl -I$(TOPDIR)/libs/lvgl/src -I$(TOPDIR)/user \
	-DLV_CONF_INCLUDE_SIMPLE -DLV_LVGL_H_INCLUDE_SIMPLE \
	-fno-lto $(stack-warning-only)
target-flags-user-apphost-main.c.o += $(target-flags-user-apphost)
target-flags-user-apphost-window.c.o += $(target-flags-user-apphost)

$(O)/user/apphost.elf: $(target-user-apphost)
target-user += $(O)/user/apphost.stripped.elf

target-flags-user-apphost-tests-selftest.c.o += $(target-flags-user-apphost)
$(O)/user/apphost-selftest.elf: $(O)/user/apphost/tests/selftest.c.o \
	$(O)/user/gui/tests/window-fake.c.o \
	$(filter-out $(O)/user/apphost/main.c.o,$(target-user-apphost))

target-flags-user-apphost-tests-packages.c.o += $(target-flags-user-apphost)
$(O)/user/app-selftest.elf: $(O)/user/apphost/tests/packages.c.o \
	$(O)/user/gui/tests/window-fake.c.o \
	$(filter-out $(O)/user/apphost/main.c.o,$(target-user-apphost))
