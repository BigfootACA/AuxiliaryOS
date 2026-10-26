# Ethernet MAC drivers add their subdirectory Makefiles here.
include $(if $(CONFIG_TULIP),$(TOPDIR)/kernel/drivers/net/ethernet/dec/Makefile)
include $(if $(CONFIG_NE2K_PCI),$(TOPDIR)/kernel/drivers/net/ethernet/8390/Makefile)
include $(if $(CONFIG_PCNET32),$(TOPDIR)/kernel/drivers/net/ethernet/amd/Makefile)
include $(if $(CONFIG_BCMGENET),$(TOPDIR)/kernel/drivers/net/ethernet/broadcom/Makefile)
include $(if $(CONFIG_STMMAC_ETH),$(TOPDIR)/kernel/drivers/net/ethernet/stmmac/Makefile)
include $(TOPDIR)/kernel/drivers/net/ethernet/intel/Makefile
include $(TOPDIR)/kernel/drivers/net/ethernet/realtek/Makefile
include $(if $(CONFIG_VMXNET3),$(TOPDIR)/kernel/drivers/net/ethernet/vmware/Makefile)
include $(if $(CONFIG_ROCKER),$(TOPDIR)/kernel/drivers/net/ethernet/rocker/Makefile)
$(O)/kernel/drivers/net/ethernet/builtin.a: $(target-kernel-drivers-net-ethernet)
target-kernel-drivers-net += $(O)/kernel/drivers/net/ethernet/builtin.a
