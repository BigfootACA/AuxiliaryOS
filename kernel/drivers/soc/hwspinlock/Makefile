target-kernel-drivers-soc-hwspinlock += $(O)/kernel/drivers/soc/hwspinlock/core.c.o
obj-y :=
obj-$(CONFIG_HWSPINLOCK_QCOM) += qcom-hwspinlock.c.o
obj-$(CONFIG_HWSPINLOCK_SUN6I) += sun6i-hwspinlock.c.o
target-kernel-drivers-soc-hwspinlock += $(addprefix $(O)/kernel/drivers/soc/hwspinlock/,$(obj-y))
$(O)/kernel/drivers/soc/hwspinlock/builtin.a: $(target-kernel-drivers-soc-hwspinlock)
target-kernel-drivers-soc += $(O)/kernel/drivers/soc/hwspinlock/builtin.a
