include $(TOPDIR)/kernel/drivers/soc/clock/clock/Makefile
target-kernel-drivers-soc-clock += $(target-kernel-drivers-soc-clock-clock)
target-kernel-drivers-soc-clock += $(O)/kernel/drivers/soc/clock/generic-clock.c.o
target-kernel-drivers-soc-clock += $(O)/kernel/drivers/soc/clock/fixed-clock.c.o
target-kernel-drivers-soc-clock += $(O)/kernel/drivers/soc/clock/pwm-clock.c.o
target-kernel-drivers-soc-clock += $(O)/kernel/drivers/soc/clock/bcm2835-clock.c.o
target-kernel-drivers-soc-clock += $(O)/kernel/drivers/soc/clock/bcm2711-dvp.c.o
target-kernel-drivers-soc-clock += $(O)/kernel/drivers/soc/clock/rpi-firmware.c.o
include $(TOPDIR)/kernel/drivers/soc/clock/qcom/Makefile
include $(TOPDIR)/kernel/drivers/soc/clock/rockchip/Makefile
include $(TOPDIR)/kernel/drivers/soc/clock/sunxi/Makefile
target-kernel-drivers-soc-clock += $(target-kernel-drivers-soc-clock-qcom)
target-kernel-drivers-soc-clock += $(target-kernel-drivers-soc-clock-rockchip)
target-kernel-drivers-soc-clock += $(target-kernel-drivers-soc-clock-sunxi)
$(O)/kernel/drivers/soc/clock/builtin.a: $(target-kernel-drivers-soc-clock)
target-kernel-drivers-soc += $(O)/kernel/drivers/soc/clock/builtin.a
