target-user-confd-core += $(O)/user/confd/store.c.o
target-user-confd-core += $(O)/user/confd/file.c.o
target-user-confd-core += $(O)/user/confd/server.c.o
target-user-confd-core += $(O)/user/confd/format.c.o
target-user-confd-core += $(O)/user/libcjson.so $(O)/user/libyaml.so
target-flags-user-confd += -I$(TOPDIR)/libs/cjson -I$(TOPDIR)/libs/libyaml/include
target-user-confd += $(O)/user/confd/main.c.o $(target-user-confd-core)
$(O)/user/confd.elf: $(target-user-confd)
target-user += $(O)/user/confd.stripped.elf
