target-user-bootmgrd-core += $(O)/user/bootmgrd/server.c.o
target-user-bootmgrd-core += $(O)/user/bootmgrd/efi.c.o
target-user-bootmgrd-core += $(O)/user/bootmgrd/boot.c.o
target-user-bootmgrd-core += $(target-user-bootmenu-core)

target-user-bootmgrd += $(O)/user/bootmgrd/main.c.o
target-user-bootmgrd += $(target-user-bootmgrd-core)

$(O)/user/bootmgrd.elf: $(target-user-bootmgrd)

target-user-bootmgrd-selftest += $(O)/user/bootmgrd/tests/selftest.c.o
target-user-bootmgrd-selftest += $(target-user-bootmgrd-core)

$(O)/user/bootmgrd-selftest.elf: $(target-user-bootmgrd-selftest)

bootmgrd-selftest: $(O)/user/bootmgrd-selftest.elf
.PHONY: bootmgrd-selftest
