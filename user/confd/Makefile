target-user-confd-core += $(O)/user/confd/store.c.o
target-user-confd-core += $(O)/user/confd/file.c.o
target-user-confd-core += $(O)/user/confd/server.c.o
target-user-confd-core += $(O)/user/confd/namespace.c.o
target-user-confd-core += $(O)/user/confd/format.c.o
target-user-confd-core += $(O)/user/confd/secret.c.o
target-user-confd-core += $(O)/user/confd/secret-file.c.o
target-user-confd-core += $(O)/user/confd/secret-crypto.c.o
target-user-confd-core += $(O)/user/confd/savedstate.c.o
target-user-confd-core += $(O)/user/confd/policy.c.o $(O)/user/confd/policy-signature.c.o
target-user-confd-core += $(O)/libs/monocypher/builtin.a
target-user-confd-core += $(O)/user/libcjson.so $(O)/user/libyaml.so
target-flags-user-confd += -I$(TOPDIR)/libs/cjson/upstream -I$(TOPDIR)/libs/libyaml/upstream/include
target-flags-user-confd += -I$(TOPDIR)/libs/monocypher/upstream/src \
	-I$(TOPDIR)/libs/monocypher/upstream/src/optional
target-user-confd += $(O)/user/confd/main.c.o $(O)/user/confd/dispatch.c.o
target-user-confd += $(O)/user/confd/confctl.c.o $(O)/user/multicall.c.o
target-user-confd += $(O)/user/confd/policyctl.c.o
target-user-confd += $(target-user-confd-core) $(O)/user/libconf.so
target-user-confctl += $(O)/user/confd/confctl-standalone.c.o $(O)/user/libconf.so
target-user-confctl += $(O)/user/confd/policyctl.c.o
target-user-confd-selftest += $(O)/user/confd/tests/selftest.c.o
target-user-confd-selftest += $(O)/user/confd/tests/boot-item.c.o
target-user-confd-selftest += $(O)/user/confd/tests/boot-item-list.c.o
target-user-confd-selftest += $(O)/user/confd/tests/boot-item-gui.c.o
target-user-confd-selftest += $(O)/user/gui/tests/window-fake.c.o
target-user-confd-selftest += $(O)/user/bootmenu/boot-item.c.o
target-user-confd-selftest += $(O)/user/bootmenu/boot-item-codec.c.o
target-user-confd-selftest += $(O)/user/bootmenu/boot-item-form.c.o
target-user-confd-selftest += $(O)/user/bootmenu/boot-item-store.c.o
target-user-confd-selftest += $(O)/user/bootmenu/boot-item-list.c.o
target-user-confd-selftest += $(O)/user/bootmenu/entry.c.o
target-user-confd-selftest += $(O)/user/bootmenu/wire.c.o
target-user-confd-selftest += $(O)/user/bootmenu/extra-data.c.o
target-user-confd-selftest += $(O)/user/bootmgrd/items.c.o
target-user-confd-selftest += $(O)/user/confd/tests/values.c.o $(target-user-confd-core)
target-user-confd-selftest += $(O)/user/confd/tests/namespaces.c.o
target-user-confd-selftest += $(O)/user/confd/tests/savedstate.c.o
target-user-confd-selftest += $(O)/user/confd/tests/secrets.c.o
target-user-confd-selftest += $(O)/user/gui/shell-prefs.c.o $(O)/user/libconf.so
target-user-confd-selftest += $(O)/user/libgui.so $(O)/user/liblvgl.so
target-flags-user-confd-tests-boot-item-gui.c.o += \
	-DLV_CONF_INCLUDE_SIMPLE -DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl -I$(TOPDIR)/libs/lvgl/src
target-user-confd-test-core := $(filter-out $(O)/user/confd/secret.c.o,$(target-user-confd-core))
target-user-confd-test-core += $(O)/user/confd/secret-test.c.o
target-flags-user-confd-test := $(target-flags-user-confd)
target-user-confd-test += $(O)/user/confd/main.c.o $(O)/user/confd/dispatch.c.o
target-user-confd-test += $(O)/user/confd/confctl.c.o $(O)/user/multicall.c.o
target-user-confd-test += $(O)/user/confd/policyctl.c.o
target-user-confd-test += $(target-user-confd-test-core) $(O)/user/libconf.so
$(O)/user/confd.elf: $(target-user-confd)
$(O)/user/confd-test.elf: $(target-user-confd-test)
$(O)/user/confctl.elf: $(target-user-confctl)
target-user += $(O)/user/confd.stripped.elf
target-user += $(O)/user/confctl.stripped.elf
