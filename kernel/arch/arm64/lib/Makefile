target-kernel-arch-arm64-lib += $(O)/kernel/arch/arm64/lib/el1.S.o
target-kernel-arch-arm64-lib += $(O)/kernel/arch/arm64/lib/el2.S.o
target-kernel-arch-arm64-lib += $(O)/kernel/arch/arm64/lib/el3.S.o
target-kernel-arch-arm64-lib += $(O)/kernel/arch/arm64/lib/arch.S.o
target-kernel-arch-arm64-lib += $(O)/kernel/arch/arm64/lib/cache.c.o
target-kernel-arch-arm64-lib += $(O)/kernel/arch/arm64/lib/cache-range.S.o
target-kernel-arch-arm64-lib += $(O)/kernel/arch/arm64/lib/cpu-power.S.o
target-kernel-arch-arm64-lib += $(O)/kernel/arch/arm64/lib/suspend.S.o
target-kernel-arch-arm64-lib += $(O)/kernel/arch/arm64/lib/debugging.c.o
$(O)/kernel/arch/arm64/lib/builtin.a: $(target-kernel-arch-arm64-lib)
target-kernel-arch-arm64 += $(O)/kernel/arch/arm64/lib/builtin.a
