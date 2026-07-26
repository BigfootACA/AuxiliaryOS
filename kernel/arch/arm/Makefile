include $(TOPDIR)/kernel/arch/arm/cpu/Makefile
include $(TOPDIR)/kernel/arch/arm/lib/Makefile
include $(TOPDIR)/kernel/arch/arm/link/Makefile
include $(TOPDIR)/kernel/arch/arm/kernel/Makefile
include $(TOPDIR)/kernel/arch/arm-shared/Makefile
$(O)/kernel/arch/arm/builtin.a: $(target-kernel-arch-arm)
target-kernel-arch += $(O)/kernel/arch/arm/builtin.a
default-ccflags += -march=armv5te -mcpu=arm926ej-s
CONFIG_USE_LIBGCC=y
