target-kernel-arch-riscv-kernel += $(O)/kernel/arch/riscv/kernel/start.S.o
target-kernel-arch-riscv-kernel += $(O)/kernel/arch/riscv/link/linux/header.S.o
target-kernel-arch-riscv-kernel += $(O)/kernel/arch/riscv/kernel/task.c.o
target-kernel-arch-riscv-kernel += $(O)/kernel/arch/riscv/kernel/reset.c.o
target-kernel-arch-riscv-kernel += $(O)/kernel/arch/riscv/kernel/switch.S.o
target-kernel-arch-riscv-kernel += $(O)/kernel/arch/riscv/kernel/user.S.o
$(O)/kernel/arch/riscv/kernel/builtin.a: $(target-kernel-arch-riscv-kernel)
target-kernel-arch-riscv += $(O)/kernel/arch/riscv/kernel/builtin.a
