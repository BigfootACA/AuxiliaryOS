include $(TOPDIR)/kernel/arch/arm64/cpu/Makefile
include $(TOPDIR)/kernel/arch/arm64/emulation/Makefile
include $(TOPDIR)/kernel/arch/arm64/lib/Makefile
include $(TOPDIR)/kernel/arch/arm64/link/Makefile
include $(TOPDIR)/kernel/arch/arm64/kernel/Makefile
include $(TOPDIR)/kernel/arch/arm-shared/Makefile
$(O)/kernel/arch/arm64/builtin.a: $(target-kernel-arch-arm64)
target-kernel-arch += $(O)/kernel/arch/arm64/builtin.a
QEMU_MACHINE ?= virt,virtualization=off
QEMU_SMP ?= 1
QEMU_MEMORY ?= 128M
QEMU_ACCEL ?= $(shell $(TOPDIR)/utils/qemu-accel.sh "$(QEMU)")
ifeq ($(QEMU_ACCEL),kvm)
QEMU_CPU ?= host
else
QEMU_CPU ?= cortex-a710
endif
default-qemu-flags += -machine $(QEMU_MACHINE)
default-qemu-flags += -accel $(QEMU_ACCEL)
default-qemu-flags += -cpu $(QEMU_CPU)
default-qemu-flags += -smp $(QEMU_SMP)
default-qemu-flags += -m $(QEMU_MEMORY)
default-ccflags += -march=armv8-a
default-ccflags += -mtune=cortex-a53
default-ccflags += -mstrict-align
# GCC's freestanding outline-atomic helper pulls in glibc's __getauxval.
default-ccflags += -mno-outline-atomics
default-ccflags += -mcmodel=small
ifeq ($(cc-family),clang)
default-ldflags += -Wl,--fix-cortex-a53-843419
else
default-ccflags += -mfix-cortex-a53-843419
endif
default-ccflags += -mfix-cortex-a53-835769
default-ccflags += -DPAGE_SIZE_BITS=12
default-ccflags += -DPHY_ADDR_BITS=48
CONFIG_USE_LIBGCC=y
# LTO can introduce 128-bit division after the linker has scanned libgcc.a.
required-symbols += __udivti3
