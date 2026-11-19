target-user-partmgr := $(O)/user/partmgr/main.c.o
target-flags-user-partmgr += -I$(TOPDIR)/user/libpartmgr
target-flags-user-partmgr.elf += -Wl,-rpath-link,$(O)/user -L$(O)/user -lgpt -lpartmgr
$(O)/user/partmgr.elf: $(target-user-partmgr) $(O)/user/libgpt.so $(O)/user/libpartmgr.so

target-user += $(O)/user/partmgr.stripped.elf

target-flags-user-partmgr-selftest += -I$(TOPDIR)/user/libpartmgr
$(O)/user/partmgr-selftest.elf: $(O)/user/partmgr/tests/selftest.c.o $(O)/user/libpartmgr.so $(O)/user/libgpt.so
