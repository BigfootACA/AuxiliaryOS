include $(if $(CONFIG_REALTEK_PHY),$(TOPDIR)/kernel/drivers/net/phy/realtek/Makefile)
include $(TOPDIR)/kernel/drivers/net/phy/core/Makefile
include $(if $(CONFIG_SFP),$(TOPDIR)/kernel/drivers/net/phy/sfp/Makefile)
target-kernel-drivers-net-phy += $(target-kernel-drivers-net-phy-core)
target-kernel-drivers-net-phy += $(O)/kernel/drivers/net/phy/fixed.c.o
target-kernel-drivers-net-phy += $(O)/kernel/drivers/net/phy/phylink.c.o
target-kernel-drivers-net-phy += $(O)/kernel/drivers/net/phy/generic.c.o
target-kernel-drivers-net-phy += $(O)/kernel/drivers/net/phy/qca808x.c.o
target-kernel-drivers-net-phy += $(target-kernel-drivers-net-phy-realtek)
obj-y :=
obj-$(CONFIG_MOTORCOMM_PHY) += motorcomm.c.o
ifeq ($(CONFIG_MOTORCOMM_PHY),y)
target-kernel-drivers-net-phy += $(patsubst $(TOPDIR)/%.c,$(O)/%.c.o,$(sort $(wildcard $(TOPDIR)/kernel/drivers/net/phy/motorcomm-data/*.c)))
endif
obj-$(CONFIG_XPOWERS_PHY) += x-powers-ac300.c.o
target-kernel-drivers-net-phy += $(addprefix $(O)/kernel/drivers/net/phy/,$(obj-y))
target-kernel-drivers-net-phy += $(target-kernel-drivers-net-phy-sfp)
$(O)/kernel/drivers/net/phy/builtin.a: $(target-kernel-drivers-net-phy)
target-kernel-drivers-net += $(O)/kernel/drivers/net/phy/builtin.a
