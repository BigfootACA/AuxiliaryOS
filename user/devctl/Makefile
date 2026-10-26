target-user-devctl += $(O)/user/devctl/main.c.o
target-user-devctl += $(O)/user/busctl/value.c.o
target-user-devctl += $(O)/user/libcjson.so
target-flags-user-devctl += -I$(TOPDIR)/libs/cjson/upstream
$(O)/user/devctl.elf: $(target-user-devctl)
target-user += $(O)/user/devctl.stripped.elf

target-user-devctl-selftest += $(O)/user/devctl/tests/selftest.c.o
target-user-devctl-selftest += $(O)/user/busctl/value.c.o
target-user-devctl-selftest += $(O)/user/libcjson.so
$(O)/user/devctl-selftest.elf: $(target-user-devctl-selftest)
