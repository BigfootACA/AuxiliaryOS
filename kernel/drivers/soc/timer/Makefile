ifeq ($(ARCH),arm)
target-kernel-drivers-soc-timer += $(O)/kernel/drivers/soc/timer/arm-arch-timer.c.o
endif
target-kernel-drivers-soc-timer += $(O)/kernel/drivers/soc/timer/arm-arch-timer-mmio.c.o
target-kernel-drivers-soc-timer += $(O)/kernel/drivers/soc/timer/sun4i-timer.c.o
$(O)/kernel/drivers/soc/timer/builtin.a: $(target-kernel-drivers-soc-timer)
target-kernel-drivers-soc += $(O)/kernel/drivers/soc/timer/builtin.a
