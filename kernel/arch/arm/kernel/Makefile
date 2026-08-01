target-kernel-arch-arm-kernel += $(O)/kernel/arch/arm/kernel/relocations.c.o
target-kernel-arch-arm-kernel += $(O)/kernel/arch/arm/kernel/start.S.o
target-kernel-arch-arm-kernel += $(O)/kernel/arch/arm/kernel/smccc.S.o
target-kernel-arch-arm-kernel += $(O)/kernel/arch/arm/kernel/task.c.o
target-kernel-arch-arm-kernel += $(O)/kernel/arch/arm/kernel/switch.S.o
target-kernel-arch-arm-kernel += $(O)/kernel/arch/arm/kernel/user.S.o
target-kernel-arch-arm-kernel += $(O)/kernel/arch/arm/kernel/secondary.S.o
target-kernel-arch-arm-kernel += $(O)/kernel/arch/arm/kernel/vectors.S.o
target-kernel-arch-arm-kernel += $(O)/kernel/arch/arm/kernel/exception.c.o
$(O)/kernel/arch/arm/kernel/builtin.a: $(target-kernel-arch-arm-kernel)
target-kernel-arch-arm += $(O)/kernel/arch/arm/kernel/builtin.a
required-symbols += vector_table
