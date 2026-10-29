# busctl, what is on IPCBUS and talking to it.

target-user-busctl += $(O)/user/busctl/main.c.o
target-user-busctl += $(O)/user/busctl/value.c.o
target-user-busctl += $(O)/user/busctl/selftest.c.o
target-user-busctl += $(O)/user/libcjson.so

target-flags-user-busctl += -I$(TOPDIR)/libs/cjson/upstream

target-user-busctl-scale-selftest += $(O)/user/busctl/tests/scale-selftest.c.o
$(O)/user/busctl-scale-selftest.elf: $(target-user-busctl-scale-selftest)
