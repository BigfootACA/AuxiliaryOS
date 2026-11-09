target-kernel-arch-riscv-lib += $(O)/kernel/arch/riscv/lib/arch.S.o
target-kernel-arch-riscv-lib += $(O)/kernel/arch/riscv/lib/fp.S.o
target-kernel-arch-riscv-lib += $(O)/kernel/arch/riscv/lib/cache.c.o
target-kernel-arch-riscv-lib += $(O)/kernel/arch/riscv/lib/debugging.c.o
target-kernel-arch-riscv-lib += $(O)/kernel/arch/riscv/lib/sbi.c.o
target-kernel-arch-riscv-lib += $(O)/kernel/arch/riscv/lib/div64.c.o
target-kernel-arch-riscv-lib += $(O)/kernel/arch/riscv/lib/atomic64.c.o
# Keep the RV32 atomic helpers visible to LTO-built callers.
target-flags-kernel-arch-riscv-lib-atomic64.c.o += -fno-lto
$(O)/kernel/arch/riscv/lib/builtin.a: $(target-kernel-arch-riscv-lib)
target-kernel-arch-riscv += $(O)/kernel/arch/riscv/lib/builtin.a
