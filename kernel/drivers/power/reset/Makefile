target-kernel-drivers-power-reset += $(O)/kernel/drivers/power/reset/core.c.o
obj-y :=
obj-$(CONFIG_RESET_QCOM) += qcom-aoss-reset.c.o qcom-pdc-reset.c.o
target-kernel-drivers-power-reset += $(addprefix $(O)/kernel/drivers/power/reset/,$(obj-y))
$(O)/kernel/drivers/power/reset/builtin.a: $(target-kernel-drivers-power-reset)
target-kernel-drivers-power += $(O)/kernel/drivers/power/reset/builtin.a
