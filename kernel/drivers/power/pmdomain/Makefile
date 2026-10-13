include $(TOPDIR)/kernel/drivers/power/pmdomain/rockchip-power-domain/Makefile
target-kernel-drivers-power-pmdomain += $(O)/kernel/drivers/power/pmdomain/core.c.o
target-kernel-drivers-power-pmdomain += $(O)/kernel/drivers/power/pmdomain/qcom-rpmhpd.c.o
target-kernel-drivers-power-pmdomain += $(O)/kernel/drivers/power/pmdomain/rockchip-power-domain/builtin.a
target-kernel-drivers-power-pmdomain += $(O)/kernel/drivers/power/pmdomain/sun50i-h6-prcm-ppu.c.o
$(O)/kernel/drivers/power/pmdomain/builtin.a: $(target-kernel-drivers-power-pmdomain)
target-kernel-drivers-power += $(O)/kernel/drivers/power/pmdomain/builtin.a
