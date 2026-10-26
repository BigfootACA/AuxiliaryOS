include $(TOPDIR)/kernel/drivers/net/ethernet/stmmac/stmmac-core/Makefile
include $(TOPDIR)/kernel/drivers/net/ethernet/stmmac/dwxgmac2/Makefile
include $(TOPDIR)/kernel/drivers/net/ethernet/stmmac/tc956x/Makefile
include $(TOPDIR)/kernel/drivers/net/ethernet/stmmac/dwmac-rk/Makefile
include $(TOPDIR)/kernel/drivers/net/ethernet/stmmac/dwmac-sun8i/Makefile
target-kernel-drivers-net-ethernet-stmmac += $(target-kernel-drivers-net-ethernet-stmmac-stmmac-core)
target-kernel-drivers-net-ethernet-stmmac += $(target-kernel-drivers-net-ethernet-stmmac-dwxgmac2)
target-kernel-drivers-net-ethernet-stmmac += $(target-kernel-drivers-net-ethernet-stmmac-tc956x)
target-kernel-drivers-net-ethernet-stmmac += $(O)/kernel/drivers/net/ethernet/stmmac/dwmac-generic.c.o
target-kernel-drivers-net-ethernet-stmmac += $(target-kernel-drivers-net-ethernet-stmmac-dwmac-rk)
target-kernel-drivers-net-ethernet-stmmac += $(target-kernel-drivers-net-ethernet-stmmac-dwmac-sun8i)
$(O)/kernel/drivers/net/ethernet/stmmac/builtin.a: $(target-kernel-drivers-net-ethernet-stmmac)
target-kernel-drivers-net-ethernet += $(O)/kernel/drivers/net/ethernet/stmmac/builtin.a
