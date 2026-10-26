target-user-btmgrd += $(O)/user/btmgrd/main.c.o
target-user-btmgrd += $(O)/user/btmgrd/daemon.c.o
target-user-btmgrd += $(O)/user/btmgrd/store.c.o
target-user-btmgrd += $(O)/user/libconf.so
$(O)/user/btmgrd.elf: $(target-user-btmgrd)
target-user += $(O)/user/btmgrd.stripped.elf

target-user-btmgrd-selftest += $(O)/user/btmgrd/selftest.c.o
target-user-btmgrd-selftest += $(O)/user/btmgrd/store.c.o
$(O)/user/btmgrd-selftest.elf: $(target-user-btmgrd-selftest)
btmgrd-selftest: $(O)/user/btmgrd-selftest.elf
.PHONY: btmgrd-selftest

target-user-btmgrd-secret-selftest += $(O)/user/btmgrd/secret-selftest.c.o
target-user-btmgrd-secret-selftest += $(O)/user/btmgrd/store.c.o
target-user-btmgrd-secret-selftest += $(O)/user/libconf.so
$(O)/user/btmgrd-secret-selftest.elf: $(target-user-btmgrd-secret-selftest)
