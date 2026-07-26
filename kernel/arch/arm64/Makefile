include $(TOPDIR)/kernel/arch/arm64/cpu/Makefile
include $(TOPDIR)/kernel/arch/arm64/lib/Makefile
include $(TOPDIR)/kernel/arch/arm64/link/Makefile
include $(TOPDIR)/kernel/arch/arm64/kernel/Makefile
include $(TOPDIR)/kernel/arch/arm-shared/Makefile
$(O)/kernel/arch/arm64/builtin.a: $(target-kernel-arch-arm64)
target-kernel-arch += $(O)/kernel/arch/arm64/builtin.a
default-qemu-flags += -machine virt,virtualization=off
default-qemu-flags += -cpu cortex-a710
default-ccflags += -march=armv8-a
default-ccflags += -mtune=cortex-a53
default-ccflags += -mstrict-align
default-ccflags += -mcmodel=small
default-ccflags += -mfix-cortex-a53-843419
default-ccflags += -mfix-cortex-a53-835769
default-ccflags += -DPAGE_SIZE_BITS=12
default-ccflags += -DPHY_ADDR_BITS=48
CONFIG_USE_LIBGCC=y
