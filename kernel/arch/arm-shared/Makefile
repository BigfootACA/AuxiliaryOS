include $(TOPDIR)/kernel/arch/arm-shared/lib/Makefile
target-kernel-arch-arm-shared += $(O)/kernel/arch/arm-shared/lib/tlb.c.o
target-kernel-arch-arm-shared += $(O)/kernel/arch/arm-shared/lib/cpu-pointer.c.o
$(O)/kernel/arch/arm-shared/builtin.a: $(target-kernel-arch-arm-shared)
target-kernel-arch += $(O)/kernel/arch/arm-shared/builtin.a
default-incs += -I$(TOPDIR)/include/arch/arm-shared
