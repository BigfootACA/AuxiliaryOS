include $(TOPDIR)/kernel/drivers/net/phy/realtek/Makefile
include $(TOPDIR)/kernel/drivers/net/phy/core/Makefile
include $(TOPDIR)/kernel/drivers/net/phy/sfp/Makefile
target-kernel-drivers-net-phy += $(target-kernel-drivers-net-phy-core)
target-kernel-drivers-net-phy += $(O)/kernel/drivers/net/phy/fixed.c.o
target-kernel-drivers-net-phy += $(O)/kernel/drivers/net/phy/phylink.c.o
target-kernel-drivers-net-phy += $(O)/kernel/drivers/net/phy/generic.c.o
target-kernel-drivers-net-phy += $(target-kernel-drivers-net-phy-realtek)
target-kernel-drivers-net-phy += $(O)/kernel/drivers/net/phy/motorcomm.c.o
target-kernel-drivers-net-phy += $(O)/kernel/drivers/net/phy/x-powers-ac300.c.o
target-kernel-drivers-net-phy += $(target-kernel-drivers-net-phy-sfp)
$(O)/kernel/drivers/net/phy/builtin.a: $(target-kernel-drivers-net-phy)
target-kernel-drivers-net += $(O)/kernel/drivers/net/phy/builtin.a
