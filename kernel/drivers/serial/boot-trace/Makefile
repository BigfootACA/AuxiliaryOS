ifeq ($(ARCH),arm64)
target-kernel-drivers-serial += $(O)/kernel/drivers/serial/boot-trace/geni.c.o
target-kernel-drivers-serial += $(O)/kernel/drivers/serial/boot-trace/pl011.c.o
target-flags-kernel-drivers-serial-boot-trace := -mgeneral-regs-only -fno-stack-protector -fno-lto
$(O)/kernel/drivers/serial/boot-trace/geni.c.o: kernel/drivers/serial/boot-trace/Makefile
$(O)/kernel/drivers/serial/boot-trace/pl011.c.o: kernel/drivers/serial/boot-trace/Makefile
endif
