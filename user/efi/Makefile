target-user-efi += $(O)/user/efi/main.c.o
$(O)/user/efi.elf: $(target-user-efi)
target-user += $(O)/user/efi.stripped.elf

$(O)/user/efi-bus-selftest.elf: $(O)/user/efi/tests/selftest.c.o
target-user += $(O)/user/efi-bus-selftest.stripped.elf
