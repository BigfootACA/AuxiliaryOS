include $(TOPDIR)/kernel/drivers/soc/phy/core/Makefile
include $(TOPDIR)/kernel/drivers/soc/phy/qcom/Makefile
include $(TOPDIR)/kernel/drivers/soc/phy/rockchip/Makefile
include $(TOPDIR)/kernel/drivers/soc/phy/sunxi/Makefile
target-kernel-drivers-soc-phy += $(target-kernel-drivers-soc-phy-core)
target-kernel-drivers-soc-phy += $(target-kernel-drivers-soc-phy-qcom)
target-kernel-drivers-soc-phy += $(target-kernel-drivers-soc-phy-rockchip)
target-kernel-drivers-soc-phy += $(target-kernel-drivers-soc-phy-sunxi)
target-kernel-drivers-soc-phy += $(O)/kernel/drivers/soc/phy/dioo/configure.c.o
target-kernel-drivers-soc-phy += $(O)/kernel/drivers/soc/phy/dioo/lifecycle.c.o
$(O)/kernel/drivers/soc/phy/builtin.a: $(target-kernel-drivers-soc-phy)
target-kernel-drivers-soc += $(O)/kernel/drivers/soc/phy/builtin.a
