include $(TOPDIR)/kernel/uefi/lib/guid/Makefile
target-kernel-uefi-lib += $(target-kernel-uefi-lib-guid)
target-kernel-uefi-lib += $(O)/kernel/uefi/lib/char16.c.o
target-kernel-uefi-lib += $(O)/kernel/uefi/lib/time-conversion.c.o
target-kernel-uefi-lib += $(O)/kernel/uefi/lib/string.c.o
target-kernel-uefi-lib += $(O)/kernel/uefi/lib/tables.c.o
target-kernel-uefi-lib += $(O)/kernel/uefi/lib/utils.c.o
$(O)/kernel/uefi/lib/builtin.a: $(target-kernel-uefi-lib)
target-kernel-uefi += $(O)/kernel/uefi/lib/builtin.a
