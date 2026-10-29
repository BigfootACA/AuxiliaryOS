target-user-confd-core += $(O)/user/confd/store.c.o
target-user-confd-core += $(O)/user/confd/file.c.o
target-user-confd-core += $(O)/user/confd/server.c.o
target-user-confd-core += $(O)/user/confd/format.c.o
target-user-confd-core += $(O)/user/confd/secret.c.o
target-user-confd-core += $(O)/user/confd/secret-file.c.o
target-user-confd-core += $(O)/user/confd/secret-crypto.c.o
target-user-confd-core += $(O)/user/libcjson.so $(O)/user/libyaml.so
target-flags-user-confd += -I$(TOPDIR)/libs/cjson/upstream -I$(TOPDIR)/libs/libyaml/upstream/include
target-user-confd += $(O)/user/confd/main.c.o $(O)/user/confd/dispatch.c.o
target-user-confd += $(O)/user/confd/confctl.c.o $(O)/user/multicall.c.o
target-user-confd += $(target-user-confd-core) $(O)/user/libconf.so
target-user-confd-selftest += $(O)/user/confd/tests/selftest.c.o
target-user-confd-selftest += $(O)/user/confd/tests/values.c.o $(target-user-confd-core)
target-user-confd-selftest += $(O)/user/confd/tests/secrets.c.o
target-user-confd-selftest += $(O)/user/gui/shell-prefs.c.o $(O)/user/libconf.so
$(O)/user/confd.elf: $(target-user-confd)
target-user += $(O)/user/confd.stripped.elf
target-user += $(O)/user/confd-selftest.stripped.elf

$(O)/user/confd-selftest.elf: $(target-user-confd-selftest)
confd-selftest: $(O)/user/confd-selftest.elf
.PHONY: confd-selftest
