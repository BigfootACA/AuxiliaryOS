target-user-confd-core += $(O)/user/confd/store.c.o
target-user-confd-core += $(O)/user/confd/file.c.o
target-user-confd-core += $(O)/user/confd/server.c.o
target-user-confd-core += $(O)/user/confd/namespace.c.o
target-user-confd-core += $(O)/user/confd/format.c.o
target-user-confd-core += $(O)/user/confd/secret.c.o
target-user-confd-core += $(O)/user/confd/secret-file.c.o
target-user-confd-core += $(O)/user/confd/secret-crypto.c.o
target-user-confd-core += $(O)/user/confd/savedstate.c.o
target-user-confd-core += $(O)/user/libcjson.so $(O)/user/libyaml.so
target-flags-user-confd += -I$(TOPDIR)/libs/cjson/upstream -I$(TOPDIR)/libs/libyaml/upstream/include
target-user-confd += $(O)/user/confd/main.c.o $(O)/user/confd/dispatch.c.o
target-user-confd += $(O)/user/confd/confctl.c.o $(O)/user/multicall.c.o
target-user-confd += $(target-user-confd-core) $(O)/user/libconf.so
target-user-confctl += $(O)/user/confd/confctl-standalone.c.o $(O)/user/libconf.so
target-user-confd-selftest += $(O)/user/confd/tests/selftest.c.o
target-user-confd-selftest += $(O)/user/confd/tests/values.c.o $(target-user-confd-core)
target-user-confd-selftest += $(O)/user/confd/tests/namespaces.c.o
target-user-confd-selftest += $(O)/user/confd/tests/savedstate.c.o
target-user-confd-selftest += $(O)/user/confd/tests/secrets.c.o
target-user-confd-selftest += $(O)/user/gui/shell-prefs.c.o $(O)/user/libconf.so
target-user-confd-test-core := $(filter-out $(O)/user/confd/secret.c.o,$(target-user-confd-core))
target-user-confd-test-core += $(O)/user/confd/secret-test.c.o
target-flags-user-confd-test := $(target-flags-user-confd)
target-user-confd-test += $(O)/user/confd/main.c.o $(O)/user/confd/dispatch.c.o
target-user-confd-test += $(O)/user/confd/confctl.c.o $(O)/user/multicall.c.o
target-user-confd-test += $(target-user-confd-test-core) $(O)/user/libconf.so
$(O)/user/confd.elf: $(target-user-confd)
$(O)/user/confd-test.elf: $(target-user-confd-test)
$(O)/user/confctl.elf: $(target-user-confctl)
target-user += $(O)/user/confd.stripped.elf
target-user += $(O)/user/confctl.stripped.elf
