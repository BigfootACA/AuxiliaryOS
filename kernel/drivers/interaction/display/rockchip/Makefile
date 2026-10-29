include $(TOPDIR)/kernel/drivers/interaction/display/rockchip/rockchip-dw-mipi-dsi/Makefile
include $(TOPDIR)/kernel/drivers/interaction/display/rockchip/vop/Makefile
include $(TOPDIR)/kernel/drivers/interaction/display/rockchip/vop2/Makefile
target-kernel-drivers-interaction-display-rockchip += $(O)/kernel/drivers/interaction/display/rockchip/display-subsystem.c.o
target-kernel-drivers-interaction-display-rockchip += $(target-kernel-drivers-interaction-display-rockchip-vop)
target-kernel-drivers-interaction-display-rockchip += $(target-kernel-drivers-interaction-display-rockchip-vop2)
target-kernel-drivers-interaction-display-rockchip += $(O)/kernel/drivers/interaction/display/rockchip/rockchip-dw-hdmi.c.o
target-kernel-drivers-interaction-display-rockchip += $(patsubst $(TOPDIR)/%.c,$(O)/%.c.o,$(sort $(wildcard $(TOPDIR)/kernel/drivers/interaction/display/rockchip/rockchip-hdmi-data/*.c)))
target-kernel-drivers-interaction-display-rockchip += $(O)/kernel/drivers/interaction/display/rockchip/rockchip-dw-hdmi-qp.c.o
target-kernel-drivers-interaction-display-rockchip += $(O)/kernel/drivers/interaction/display/rockchip/rockchip-dw-dp.c.o
target-kernel-drivers-interaction-display-rockchip += $(O)/kernel/drivers/interaction/display/rockchip/rockchip-analogix-dp.c.o
target-kernel-drivers-interaction-display-rockchip += $(target-kernel-drivers-interaction-display-rockchip-rockchip-dw-mipi-dsi)
target-kernel-drivers-interaction-display-rockchip += $(O)/kernel/drivers/interaction/display/rockchip/rockchip-dw-mipi-dsi2.c.o
