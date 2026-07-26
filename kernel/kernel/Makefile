target-kernel-kernel += $(O)/kernel/kernel/data.S.o
target-kernel-kernel += $(O)/kernel/kernel/fdt.c.o
target-kernel-kernel += $(O)/kernel/kernel/log.c.o
target-kernel-kernel += $(O)/kernel/kernel/main.c.o
target-kernel-kernel += $(O)/kernel/kernel/mmio.c.o
target-kernel-kernel += $(O)/kernel/kernel/panic.c.o
target-kernel-kernel += $(O)/kernel/kernel/reboot.c.o
target-kernel-kernel += $(O)/kernel/kernel/cmdline.c.o
target-kernel-kernel += $(O)/kernel/kernel/initdata.c.o
target-kernel-kernel += $(O)/kernel/kernel/debugging.c.o
target-kernel-kernel += $(O)/kernel/kernel/warning.c.o
target-kernel-kernel += $(O)/kernel/kernel/spinlock.c.o
target-kernel-kernel += $(O)/kernel/kernel/feature.c.o
target-kernel-kernel += $(O)/kernel/kernel/sleep.c.o
target-kernel-kernel += $(O)/kernel/kernel/hello.cpp.o
$(O)/kernel/kernel/builtin.a: $(target-kernel-kernel)
target-kernel += $(O)/kernel/kernel/builtin.a
required-symbols += kernel_main
