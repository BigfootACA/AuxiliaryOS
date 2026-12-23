pkgd-builtin-objs := $(patsubst $(TOPDIR)/%.c,$(O)/%.c.o,$(wildcard $(TOPDIR)/user/*/pkgd-registration.c))
$(O)/user/esysmgr.elf: $(pkgd-builtin-objs)
target-user-pkgd-base += $(pkgd-builtin-objs)
$(O)/user/ktests/pkgd-selftest.o: $(patsubst $(O)/%,$(O)/user/ktests/obj/%,$(pkgd-builtin-objs))
target-user-pkgd-base += $(O)/user/pkgd/manifest.c.o $(O)/user/pkgd/archive.c.o $(O)/user/pkgd/security.c.o $(O)/user/pkgd/snapshot.c.o $(O)/user/pkgd/system-image.c.o \
	$(O)/user/gui/desktop-entry.c.o $(O)/user/gui/app-principal.c.o
target-user-pkgd-core += $(target-user-pkgd-base) $(O)/user/pkgd/service.c.o
target-user-pkgd-core += $(O)/user/libcompress.so $(O)/user/libconf.so $(O)/libs/libzip/builtin.a
target-flags-user-pkgd += -I$(TOPDIR)/include -I$(TOPDIR)/libs/mxml \
	-I$(TOPDIR)/libs/cjson/upstream -I$(TOPDIR)/user \
	-I$(TOPDIR)/libs/libzip -I$(TOPDIR)/libs/libzip/upstream/lib $(mbedtls-user-flags)
target-flags-user-pkgd += -fno-lto $(stack-unlimited)
ifeq ($(TEST_FIXTURES),1)
target-flags-user-pkgd += -DPKGD_TEST
endif
target-flags-user-pkgd-app-api.c.o += $(target-flags-user-pkgd-launch)
target-flags-user-pkgd-launch += -I$(TOPDIR)/include -I$(TOPDIR)/include/stdc -I$(TOPDIR)/libs/mxml \
	-I$(TOPDIR)/libs/cjson/upstream -I$(TOPDIR)/libs/lvgl -I$(TOPDIR)/libs/lvgl/src \
	-I$(TOPDIR)/user -DLV_CONF_INCLUDE_SIMPLE -DLV_LVGL_H_INCLUDE_SIMPLE \
	-fno-lto $(stack-warning-only)
target-flags-user-pkgd-launch.c.o += $(target-flags-user-pkgd-launch)
target-flags-user-pkgd-tests-service.c.o += $(target-flags-user-pkgd) -DPKGD_TEST
target-flags-user-ktests-obj-user-pkgd-tests-service.c.o += $(target-flags-user-pkgd) -DPKGD_TEST
target-flags-user-pkgd-tests-selftest.c.o += -DPKGD_TEST
target-flags-ktests-user-pkgd-security.c.o += -DPKGD_TEST
$(O)/user/pkgd/tests/service.c.o $(O)/user/ktests/obj/user/pkgd/tests/service.c.o: $(TOPDIR)/user/pkgd/service.c
target-flags-user-pkg += $(target-flags-user-pkgd)
target-user-pkgd += $(O)/user/pkgd/main.c.o $(O)/user/pkgd/dispatch.c.o
target-user-pkgd += $(O)/user/pkgd/cli.c.o $(O)/user/pkgd/android.c.o
target-user-pkgd += $(O)/user/multicall.c.o
target-user-pkgd += $(target-user-pkgd-core) $(O)/user/libcjson.so $(O)/libs/mbedtls/builtin.a
target-user-pkgd += $(O)/user/pkgd/launch.c.o $(O)/user/multicall.c.o
target-user-pkgd += $(O)/user/pkgd/app-api.c.o
target-user-pkgd += $(target-user-pkgd-core) $(O)/user/libcjson.so
target-user-pkgd += $(O)/user/libhttp/http.c.o $(O)/libs/mbedtls/builtin.a
target-user-pkgd += $(O)/user/libgui.so $(O)/user/libguiscript.so $(O)/user/libscript.so
pkgd-mxml-objects := $(patsubst $(TOPDIR)/%.c,$(O)/%.c.o,$(sort $(wildcard $(TOPDIR)/libs/mxml/mxml-*.c)))
target-user-pkgd-selftest += $(O)/user/pkgd/tests/selftest.c.o $(O)/user/pkgd/tests/service.c.o $(O)/user/pkgd/tests/snapshot.c.o \
	$(target-user-pkgd-base) $(O)/user/libcompress.so $(O)/libs/libzip/builtin.a \
	$(O)/user/libcjson.so $(O)/user/libconf.so $(O)/user/libhttp/http.c.o \
	$(O)/libs/mbedtls/builtin.a $(pkgd-mxml-objects) $(O)/user/libgui.so
target-user-pkgd-core += $(pkgd-mxml-objects)
$(O)/user/pkgd.elf: $(target-user-pkgd)
target-user += $(O)/user/pkgd.stripped.elf
