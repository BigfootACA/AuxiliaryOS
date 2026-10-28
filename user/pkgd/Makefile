target-user-pkgd-base += $(O)/user/pkgd/manifest.c.o $(O)/user/pkgd/archive.c.o
target-user-pkgd-core += $(target-user-pkgd-base) $(O)/user/pkgd/service.c.o
target-user-pkgd-core += $(O)/user/libcompress.so $(O)/libs/libzip/builtin.a
target-flags-user-pkgd += -I$(TOPDIR)/include -I$(TOPDIR)/libs/mxml \
	-I$(TOPDIR)/libs/cjson/upstream -I$(TOPDIR)/user \
	-I$(TOPDIR)/libs/libzip -I$(TOPDIR)/libs/libzip/upstream/lib $(mbedtls-user-flags)
target-flags-user-pkgd += -fno-lto -Wno-stack-usage
target-flags-user-pkgd-tests-service.c.o += $(target-flags-user-pkgd) -DPKGD_TEST
target-flags-user-pkgd-tests-selftest.c.o += -DPKGD_TEST
target-flags-user-pkg += $(target-flags-user-pkgd)
target-user-pkgd += $(O)/user/pkgd/main.c.o $(target-user-pkgd-core) $(O)/user/libcjson.so $(O)/libs/mbedtls/builtin.a
target-user-pkg += $(O)/user/pkgd/cli.c.o $(target-user-pkgd-core) $(O)/user/libcjson.so $(O)/libs/mbedtls/builtin.a
pkgd-mxml-objects := $(patsubst $(TOPDIR)/%.c,$(O)/%.c.o,$(sort $(wildcard $(TOPDIR)/libs/mxml/mxml-*.c)))
target-user-pkgd-selftest += $(O)/user/pkgd/tests/selftest.c.o $(O)/user/pkgd/tests/service.c.o \
	$(target-user-pkgd-base) $(O)/user/libcompress.so $(O)/libs/libzip/builtin.a \
	$(O)/user/libcjson.so $(O)/libs/mbedtls/builtin.a $(pkgd-mxml-objects)
target-user-pkgd-core += $(pkgd-mxml-objects)
$(O)/user/pkgd.elf: $(target-user-pkgd)
$(O)/user/pkg.elf: $(target-user-pkg)
$(O)/user/pkgd-selftest.elf: $(target-user-pkgd-selftest) $(O)/libs/mxml/builtin.a
target-user += $(O)/user/pkgd.stripped.elf $(O)/user/pkgd-selftest.stripped.elf
target-user += $(O)/user/pkg.stripped.elf
pkgd-selftest: $(O)/user/pkgd-selftest.elf
.PHONY: pkgd-selftest
target-flags-user-pkgd-launch += -I$(TOPDIR)/include -I$(TOPDIR)/include/stdc -I$(TOPDIR)/libs/mxml \
	-I$(TOPDIR)/libs/cjson/upstream \
	-I$(TOPDIR)/libs/lvgl -I$(TOPDIR)/libs/lvgl/src -I$(TOPDIR)/user \
	-DLV_CONF_INCLUDE_SIMPLE -DLV_LVGL_H_INCLUDE_SIMPLE \
	-fno-lto -Wno-error=stack-usage=4096
target-flags-user-pkgd-launch.c.o += $(target-flags-user-pkgd-launch)
target-user-pkgd-launch += $(O)/user/pkgd/launch.c.o $(O)/user/pkgd/manifest.c.o \
	$(O)/user/libgui.so $(O)/user/libguiscript.so $(O)/user/libscript.so \
	$(O)/user/libmxml.so $(O)/user/libcjson.so
$(O)/user/pkgd-launch.elf: $(target-user-pkgd-launch)
target-user += $(O)/user/pkgd-launch.stripped.elf
