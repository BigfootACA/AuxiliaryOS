ifeq ($(ARCH),arm)
target-kernel-drivers-soc-timer += $(O)/kernel/drivers/soc/timer/arm-arch-timer.c.o
endif
ifneq ($(filter arm arm64,$(ARCH)),)
target-kernel-drivers-soc-timer += $(O)/kernel/drivers/soc/timer/arm-arch-timer-mmio.c.o
endif
obj-y :=
obj-$(CONFIG_IRQ_SUNXI) += sun4i-timer.c.o
target-kernel-drivers-soc-timer += $(addprefix $(O)/kernel/drivers/soc/timer/,$(obj-y))
$(O)/kernel/drivers/soc/timer/builtin.a: $(target-kernel-drivers-soc-timer)
target-kernel-drivers-soc += $(O)/kernel/drivers/soc/timer/builtin.a
