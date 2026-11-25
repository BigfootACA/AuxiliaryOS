target-kernel-bootstrap := $(O)/kernel/kernel/data.S.o
target-kernel-kernel += $(O)/kernel/kernel/skbuff.c.o
target-kernel-kernel += $(O)/kernel/kernel/rcupdate.c.o
target-kernel-kernel += $(O)/kernel/kernel/idr.c.o
include $(TOPDIR)/kernel/kernel/boot-trace/Makefile
target-kernel-kernel += $(O)/kernel/kernel/fdt.c.o
target-kernel-kernel += $(O)/kernel/kernel/boot-info.c.o
include $(TOPDIR)/kernel/kernel/log/Makefile
target-kernel-kernel += $(target-kernel-kernel-log)
include $(TOPDIR)/kernel/kernel/irq/Makefile
target-kernel-kernel += $(target-kernel-kernel-irq)
target-kernel-kernel += $(O)/kernel/kernel/main.c.o
target-kernel-kernel += $(O)/kernel/kernel/test.c.o
target-kernel-kernel += $(O)/kernel/kernel/mmio.c.o
target-kernel-kernel += $(O)/kernel/kernel/panic.c.o
target-kernel-kernel += $(O)/kernel/kernel/panic-smp.c.o
target-kernel-kernel += $(O)/kernel/kernel/reboot.c.o
target-kernel-kernel += $(O)/kernel/kernel/sysrq.c.o
target-kernel-kernel += $(O)/kernel/kernel/board-serial.c.o
target-kernel-kernel += $(O)/kernel/kernel/cmdline.c.o
target-kernel-kernel += $(O)/kernel/kernel/charger-policy.c.o
target-kernel-kernel += $(O)/kernel/kernel/charger-mode.c.o
target-kernel-kernel += $(O)/kernel/kernel/charger-display.c.o
target-kernel-kernel += $(O)/kernel/kernel/initdata.c.o
target-kernel-kernel += $(O)/kernel/kernel/debugging.c.o
target-kernel-kernel += $(O)/kernel/kernel/warning.c.o
target-kernel-kernel += $(O)/kernel/kernel/spinlock.c.o
target-kernel-kernel += $(O)/kernel/kernel/feature.c.o
target-kernel-kernel += $(O)/kernel/kernel/sleep.c.o
target-kernel-kernel += $(O)/kernel/kernel/clocksource.c.o
target-kernel-kernel += $(O)/kernel/kernel/system-state.c.o
target-kernel-kernel += $(O)/kernel/kernel/system-objects.c.o
target-kernel-kernel += $(O)/kernel/kernel/boot-objects.c.o
target-kernel-kernel += $(O)/kernel/kernel/mount-objects.c.o
target-kernel-kernel += $(O)/kernel/kernel/task-objects.c.o
target-kernel-kernel += $(O)/kernel/kernel/trace.c.o
target-kernel-kernel += $(O)/kernel/kernel/hello.cpp.o
$(O)/kernel/kernel/builtin.a: $(target-kernel-kernel)
target-kernel += $(O)/kernel/kernel/builtin.a
required-symbols += kernel_main cpp_entry
