include $(TOPDIR)/kernel/drivers/connections/pwm/qcom-lpg/Makefile
target-kernel-drivers-connections-pwm += $(O)/kernel/drivers/connections/pwm/core.c.o
target-kernel-drivers-connections-pwm += $(O)/kernel/drivers/connections/pwm/sun4i-pwm.c.o
target-kernel-drivers-connections-pwm += $(O)/kernel/drivers/connections/pwm/sun20i-pwm.c.o
target-kernel-drivers-connections-pwm += $(O)/kernel/drivers/connections/pwm/bcm2835-pwm.c.o
target-kernel-drivers-connections-pwm += $(O)/kernel/drivers/connections/pwm/rockchip-pwm.c.o
$(O)/kernel/drivers/connections/pwm/builtin.a: $(target-kernel-drivers-connections-pwm)
target-kernel-drivers-connections += $(O)/kernel/drivers/connections/pwm/builtin.a
