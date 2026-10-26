include $(if $(CONFIG_PWM_QCOM_LPG),$(TOPDIR)/kernel/drivers/connections/pwm/qcom-lpg/Makefile)
target-kernel-drivers-connections-pwm += $(O)/kernel/drivers/connections/pwm/core.c.o
obj-y :=
obj-$(CONFIG_PWM_SUNXI) += sun4i-pwm.c.o sun20i-pwm.c.o
obj-$(CONFIG_PWM_BCM2835) += bcm2835-pwm.c.o
obj-$(CONFIG_PWM_ROCKCHIP) += rockchip-pwm.c.o
target-kernel-drivers-connections-pwm += $(addprefix $(O)/kernel/drivers/connections/pwm/,$(obj-y))
$(O)/kernel/drivers/connections/pwm/builtin.a: $(target-kernel-drivers-connections-pwm)
target-kernel-drivers-connections += $(O)/kernel/drivers/connections/pwm/builtin.a
