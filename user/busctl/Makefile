# busctl, what is on IPCBUS and talking to it.

target-user-busctl += $(O)/user/busctl/main.c.o
target-user-busctl += $(O)/user/busctl/value.c.o
target-user-busctl += $(O)/user/libcjson.so

target-flags-user-busctl += -I$(TOPDIR)/libs/cjson

$(O)/user/busctl.elf: $(target-user-busctl)
target-user += $(O)/user/busctl.stripped.elf
