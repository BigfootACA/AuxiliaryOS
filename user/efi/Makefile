target-user-efi += $(O)/user/efi/main.c.o
target-user-efi += $(O)/user/efi/client.c.o
target-user-efi += $(O)/user/efi/console.c.o
$(O)/user/efi.elf: $(target-user-efi)
target-user += $(O)/user/efi.stripped.elf

$(O)/user/efi-initrd-isolation.elf: $(O)/user/efi/tests/loadfile2-isolation.c.o $(O)/user/efi/client.c.o
$(O)/user/efi-access-selftest.elf: $(O)/user/efi/tests/access.c.o $(O)/user/efi/client.c.o
