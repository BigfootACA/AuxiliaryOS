include $(TOPDIR)/kernel/arch/arm/cpu/Makefile
include $(TOPDIR)/kernel/arch/arm/lib/Makefile
include $(TOPDIR)/kernel/arch/arm/link/Makefile
include $(TOPDIR)/kernel/arch/arm/kernel/Makefile
include $(TOPDIR)/kernel/arch/arm-shared/Makefile
$(O)/kernel/arch/arm/builtin.a: $(target-kernel-arch-arm)
target-kernel-arch += $(O)/kernel/arch/arm/builtin.a
QEMU_MACHINE ?= virt,virtualization=off
QEMU_CPU ?= cortex-a7
QEMU_SMP ?= 1
QEMU_MEMORY ?= 128M
QEMU_ACCEL ?= tcg
default-qemu-flags += -machine $(QEMU_MACHINE)
default-qemu-flags += -accel $(QEMU_ACCEL)
default-qemu-flags += -cpu $(QEMU_CPU)
default-qemu-flags += -smp $(QEMU_SMP)
default-qemu-flags += -m $(QEMU_MEMORY)
default-ccflags += -mcpu=cortex-a7
default-ccflags += -marm
default-ccflags += -mfloat-abi=soft
default-ccflags += -mfpu=vfpv4
# UEFI and shared kernel/userspace structures require int-sized enums.
default-ccflags += -fno-short-enums
# Soft-float libgcc helpers exchange only numbers, despite their enum tag.
ifeq ($(cc-family),gcc)
CCLD += -Wl,--no-enum-size-warning
endif
default-ccflags += -DPAGE_SIZE_BITS=12
default-ccflags += -DPHY_ADDR_BITS=32
default-ccflags += -fPIC

# The GCC/BFD LTO link drops ARM EABI helpers from thin archives.
# Keep optimization enabled, but emit regular ARM32 C/C++ objects.
ifdef OPTIMIZE
ifneq ($(OPTIMIZE),0)
default-cflags += -fno-lto
default-cxxflags += -fno-lto
endif
endif

CONFIG_USE_LIBGCC=y
