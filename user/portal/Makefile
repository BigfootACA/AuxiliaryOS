target-flags-user-portal += -DLV_CONF_INCLUDE_SIMPLE -DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl -I$(TOPDIR)/libs/lvgl/src $(mbedtls-user-flags)
target-flags-user-portal-tests-selftest.c.o += \
	$(call gcc-only,-Wno-error=stack-usage=4096)
target-user-portal-core += $(O)/user/portal/protocol.c.o $(O)/user/portal/server.c.o
target-user-portal-core += $(O)/user/portal/permission-catalog.c.o
target-user-portal-core += $(O)/user/portal/window.c.o $(O)/user/portal/adb.c.o
target-user-portal-core += $(O)/user/portal/credentials.c.o $(O)/user/portal/chooser.c.o
target-user-portal-core += $(O)/user/portal/uri.c.o
target-user-portal-core += $(O)/user/portal/notify.c.o
target-user-portal-core += $(O)/user/notification/protocol.c.o $(O)/user/notification/client.c.o
target-user-portal-core += $(O)/user/file-manager/path.c.o
target-user-portal-core += $(O)/user/gui/app-principal.c.o $(O)/user/gui/desktop-entry.c.o
target-user-portal-core += $(O)/user/desktop-shell/icons.c.o
target-user-portal-core += $(O)/user/desktop-shell/icons.S.o
target-user-portal-core += $(O)/user/libgui.so $(O)/user/liblvgl.so
target-user-portal-core += $(O)/libs/mbedtls/builtin.a
target-user-portal-core += $(O)/user/libconf.so
target-user-portald += $(O)/user/portal/main.c.o $(target-user-portal-core)
$(O)/user/portald.elf: $(target-user-portald)
target-user-portal-selftest += $(O)/user/portal/tests/selftest.c.o $(target-user-portal-core)
target-user-portal-selftest += $(O)/user/portal/tests/auth.c.o
target-user-portal-selftest += $(O)/user/portal/tests/fuse-store.c.o $(O)/user/libfuse3.so
target-user-portal-selftest += $(O)/user/gui/tests/window-fake.c.o
target-user-portal-selftest += $(target-user-notification-ui)
$(O)/user/portal-selftest.elf: $(target-user-portal-selftest)
target-user-portal-overlay-test += $(O)/user/portal/tests/overlay.c.o $(O)/user/libgui.so
$(O)/user/portal-overlay-test.elf: $(target-user-portal-overlay-test)
portal-selftest: $(O)/user/portal-selftest.elf
.PHONY: portal-selftest
