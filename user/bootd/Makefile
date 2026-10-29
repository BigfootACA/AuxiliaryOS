target-user-bootd += $(O)/user/bootd/dispatch.c.o $(O)/user/multicall.c.o
target-user-bootd += $(sort $(target-user-bootmgrd) $(target-user-efi))

$(O)/user/bootd.elf: $(target-user-bootd)
target-user += $(O)/user/bootd.stripped.elf
