include $(TOPDIR)/kernel/arch/arm/cpu/Makefile
include $(TOPDIR)/kernel/arch/arm/lib/Makefile
include $(TOPDIR)/kernel/arch/arm/link/Makefile
include $(TOPDIR)/kernel/arch/arm/kernel/Makefile
include $(TOPDIR)/kernel/arch/arm-shared/Makefile
$(O)/kernel/arch/arm/builtin.a: $(target-kernel-arch-arm)
target-kernel-arch += $(O)/kernel/arch/arm/builtin.a
default-ccflags += -mcpu=cortex-a7
default-ccflags += -marm
default-ccflags += -mfloat-abi=soft
default-ccflags += -mfpu=vfpv4
default-ccflags += -DPAGE_SIZE_BITS=12
default-ccflags += -DPHY_ADDR_BITS=32
default-ccflags += -fPIC
CONFIG_USE_LIBGCC=y
