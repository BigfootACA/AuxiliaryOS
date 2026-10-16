target-kernel-kexec += $(O)/kernel/kexec/plan.c.o
target-kernel-kexec += $(O)/kernel/kexec/resources.c.o
target-kernel-kexec += $(O)/kernel/kexec/reserved.c.o
target-kernel-kexec += $(O)/kernel/kexec/moves.c.o
target-kernel-kexec += $(O)/kernel/kexec/transaction.c.o
target-kernel-kexec += $(O)/kernel/kexec/arm64-image.c.o
target-kernel-kexec += $(O)/kernel/kexec/control.c.o
include $(TOPDIR)/kernel/kexec/linux/Makefile
include $(TOPDIR)/kernel/kexec/platform/Makefile
target-kernel-kexec += $(target-kernel-kexec-platform)
include $(TOPDIR)/kernel/kexec/devices/Makefile
target-kernel-kexec += $(target-kernel-kexec-devices)
ifeq ($(ARCH),arm64)
include $(TOPDIR)/kernel/kexec/arm64/Makefile
target-kernel-kexec += $(target-kernel-kexec-arm64)
endif
$(O)/kernel/kexec/builtin.a: $(target-kernel-kexec)
target-kernel += $(O)/kernel/kexec/builtin.a
