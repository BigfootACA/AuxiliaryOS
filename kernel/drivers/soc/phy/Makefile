include $(TOPDIR)/kernel/drivers/soc/phy/core/Makefile
include $(TOPDIR)/kernel/drivers/soc/phy/qcom/Makefile
include $(TOPDIR)/kernel/drivers/soc/phy/rockchip/Makefile
include $(TOPDIR)/kernel/drivers/soc/phy/sunxi/Makefile
target-kernel-drivers-soc-phy += $(target-kernel-drivers-soc-phy-core)
target-kernel-drivers-soc-phy += $(target-kernel-drivers-soc-phy-qcom)
target-kernel-drivers-soc-phy += $(target-kernel-drivers-soc-phy-rockchip)
target-kernel-drivers-soc-phy += $(target-kernel-drivers-soc-phy-sunxi)
$(O)/kernel/drivers/soc/phy/builtin.a: $(target-kernel-drivers-soc-phy)
target-kernel-drivers-soc += $(O)/kernel/drivers/soc/phy/builtin.a
