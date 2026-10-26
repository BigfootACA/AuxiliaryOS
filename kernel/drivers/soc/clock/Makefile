include $(TOPDIR)/kernel/drivers/soc/clock/clock/Makefile
target-kernel-drivers-soc-clock += $(target-kernel-drivers-soc-clock-clock)
target-kernel-drivers-soc-clock += $(O)/kernel/drivers/soc/clock/generic-clock.c.o
target-kernel-drivers-soc-clock += $(O)/kernel/drivers/soc/clock/fixed-clock.c.o
target-kernel-drivers-soc-clock += $(O)/kernel/drivers/soc/clock/pwm-clock.c.o
include $(if $(CONFIG_COMMON_CLK_QCOM),$(TOPDIR)/kernel/drivers/soc/clock/qcom/Makefile)
include $(if $(CONFIG_COMMON_CLK_ROCKCHIP),$(TOPDIR)/kernel/drivers/soc/clock/rockchip/Makefile)
include $(if $(CONFIG_COMMON_CLK_SUNXI),$(TOPDIR)/kernel/drivers/soc/clock/sunxi/Makefile)
obj-y :=
obj-$(CONFIG_COMMON_CLK_BCM2835) += bcm2835-clock.c.o bcm2711-dvp.c.o rpi-firmware.c.o
target-kernel-drivers-soc-clock += $(addprefix $(O)/kernel/drivers/soc/clock/,$(obj-y))
target-kernel-drivers-soc-clock += $(target-kernel-drivers-soc-clock-qcom)
target-kernel-drivers-soc-clock += $(target-kernel-drivers-soc-clock-rockchip)
target-kernel-drivers-soc-clock += $(target-kernel-drivers-soc-clock-sunxi)
$(O)/kernel/drivers/soc/clock/builtin.a: $(target-kernel-drivers-soc-clock)
target-kernel-drivers-soc += $(O)/kernel/drivers/soc/clock/builtin.a
