ifeq ($(ARCH),arm64)
target-kernel-kernel += $(O)/kernel/kernel/boot-trace/core.c.o
target-flags-kernel-kernel-boot-trace := -mgeneral-regs-only -fno-stack-protector -fno-lto
$(O)/kernel/kernel/boot-trace/core.c.o: kernel/kernel/boot-trace/Makefile
endif
