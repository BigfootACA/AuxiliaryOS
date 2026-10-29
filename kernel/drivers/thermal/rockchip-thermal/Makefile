target-kernel-drivers-thermal-rockchip-thermal += $(O)/kernel/drivers/thermal/rockchip-thermal/core.c.o
target-kernel-drivers-thermal-rockchip-thermal += $(O)/kernel/drivers/thermal/rockchip-thermal/registration.c.o
target-kernel-drivers-thermal-rockchip-thermal += $(patsubst $(TOPDIR)/%.c,$(O)/%.c.o,$(sort $(wildcard $(TOPDIR)/kernel/drivers/thermal/rockchip-thermal-data/*.c)))
$(O)/kernel/drivers/thermal/rockchip-thermal/builtin.a: $(target-kernel-drivers-thermal-rockchip-thermal)
target-kernel-drivers-thermal += $(O)/kernel/drivers/thermal/rockchip-thermal/builtin.a
