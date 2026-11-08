include $(TOPDIR)/kernel/arch/riscv/cpu/Makefile
include $(TOPDIR)/kernel/arch/riscv/kernel/Makefile
include $(TOPDIR)/kernel/arch/riscv/lib/Makefile
include $(TOPDIR)/kernel/arch/riscv/link/Makefile
include $(TOPDIR)/kernel/arch/riscv-shared/Makefile
$(O)/kernel/arch/riscv/builtin.a: $(target-kernel-arch-riscv)
target-kernel-arch += $(O)/kernel/arch/riscv/builtin.a
QEMU_MACHINE ?= virt
QEMU_SMP ?= 1
QEMU_MEMORY ?= 128M
default-qemu-flags += -machine $(QEMU_MACHINE)
default-qemu-flags += -smp $(QEMU_SMP)
default-qemu-flags += -m $(QEMU_MEMORY)
ifneq ($(filter riscv32,$(ARCH)),)
default-ccflags += -march=rv32gc
else
default-ccflags += -march=rv64gc
endif
default-ccflags += -mcmodel=medany
default-ccflags += -DPAGE_SIZE_BITS=12
default-ccflags += -DPHY_ADDR_BITS=56

# RISC-V compiler-generated helpers come from the compiler runtime.
CONFIG_USE_LIBGCC=y
