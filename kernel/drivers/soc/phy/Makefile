include $(TOPDIR)/kernel/drivers/soc/phy/core/Makefile
include $(if $(CONFIG_PHY_QCOM),$(TOPDIR)/kernel/drivers/soc/phy/qcom/Makefile)
include $(if $(CONFIG_PHY_ROCKCHIP),$(TOPDIR)/kernel/drivers/soc/phy/rockchip/Makefile)
include $(if $(CONFIG_PHY_SUNXI),$(TOPDIR)/kernel/drivers/soc/phy/sunxi/Makefile)
target-kernel-drivers-soc-phy += $(target-kernel-drivers-soc-phy-core)
target-kernel-drivers-soc-phy += $(target-kernel-drivers-soc-phy-qcom)
target-kernel-drivers-soc-phy += $(target-kernel-drivers-soc-phy-rockchip)
target-kernel-drivers-soc-phy += $(target-kernel-drivers-soc-phy-sunxi)
obj-y :=
obj-$(CONFIG_PHY_DIOO) += dioo/configure.c.o dioo/lifecycle.c.o
obj-$(CONFIG_PHY_NXP_EUSB2) += nxp/nxp-eusb2-repeater.c.o
target-kernel-drivers-soc-phy += $(addprefix $(O)/kernel/drivers/soc/phy/,$(obj-y))
$(O)/kernel/drivers/soc/phy/builtin.a: $(target-kernel-drivers-soc-phy)
target-kernel-drivers-soc += $(O)/kernel/drivers/soc/phy/builtin.a
