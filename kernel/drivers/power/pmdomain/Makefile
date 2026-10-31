include $(if $(CONFIG_QCOM_RPMPD),$(TOPDIR)/kernel/drivers/power/pmdomain/qcom-rpmpd/Makefile)
include $(if $(CONFIG_ROCKCHIP_PM_DOMAINS),$(TOPDIR)/kernel/drivers/power/pmdomain/rockchip-power-domain/Makefile)
target-kernel-drivers-power-pmdomain += $(O)/kernel/drivers/power/pmdomain/core.c.o
obj-y :=
obj-$(CONFIG_QCOM_RPMHPD) += qcom-rpmhpd.c.o qcom-rpmhpd-bus.c.o
obj-$(CONFIG_QCOM_RPMHPD) += qcom-rpmhpd-acpi.c.o
target-kernel-drivers-power-pmdomain += $(O)/kernel/drivers/pci/qcom-dw/acpi.c.o
target-flags-kernel-drivers-pci-qcom-dw-acpi.c.o += -Wno-unused-parameter
obj-$(CONFIG_QCOM_RPMPD) += qcom-rpmpd/builtin.a
obj-$(CONFIG_ROCKCHIP_PM_DOMAINS) += rockchip-power-domain/builtin.a
obj-$(CONFIG_SUN50I_PPU) += sun50i-h6-prcm-ppu.c.o
target-kernel-drivers-power-pmdomain += $(addprefix $(O)/kernel/drivers/power/pmdomain/,$(obj-y))
$(O)/kernel/drivers/power/pmdomain/builtin.a: $(target-kernel-drivers-power-pmdomain)
target-kernel-drivers-power += $(O)/kernel/drivers/power/pmdomain/builtin.a
