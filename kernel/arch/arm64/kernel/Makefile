target-kernel-arch-arm64-kernel += $(O)/kernel/arch/arm64/kernel/relocations.c.o
target-kernel-arch-arm64-kernel += $(O)/kernel/arch/arm64/kernel/start.S.o
target-kernel-arch-arm64-kernel += $(O)/kernel/arch/arm64/kernel/smccc.S.o
target-kernel-arch-arm64-kernel += $(O)/kernel/arch/arm64/kernel/implement.c.o
target-kernel-arch-arm64-kernel += $(O)/kernel/arch/arm64/kernel/task.c.o
target-kernel-arch-arm64-kernel += $(O)/kernel/arch/arm64/kernel/sve.S.o
target-kernel-arch-arm64-kernel += $(O)/kernel/arch/arm64/kernel/switch.S.o
target-kernel-arch-arm64-kernel += $(O)/kernel/arch/arm64/kernel/user.S.o
target-kernel-arch-arm64-kernel += $(O)/kernel/arch/arm64/kernel/panic.c.o
required-symbols += arch_panic_counter_get arch_panic_counter_read
required-symbols += arch_reset_fallback_supported arch_reset_fallback
$(O)/kernel/arch/arm64/kernel/builtin.a: $(target-kernel-arch-arm64-kernel)
target-kernel-arch-arm64 += $(O)/kernel/arch/arm64/kernel/builtin.a
