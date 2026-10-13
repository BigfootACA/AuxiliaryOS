# Ethernet MAC drivers add their subdirectory Makefiles here.
include $(TOPDIR)/kernel/drivers/net/ethernet/dec/Makefile
include $(TOPDIR)/kernel/drivers/net/ethernet/8390/Makefile
include $(TOPDIR)/kernel/drivers/net/ethernet/amd/Makefile
include $(TOPDIR)/kernel/drivers/net/ethernet/broadcom/Makefile
include $(TOPDIR)/kernel/drivers/net/ethernet/stmmac/Makefile
include $(TOPDIR)/kernel/drivers/net/ethernet/intel/Makefile
include $(TOPDIR)/kernel/drivers/net/ethernet/realtek/Makefile
include $(TOPDIR)/kernel/drivers/net/ethernet/vmware/Makefile
include $(TOPDIR)/kernel/drivers/net/ethernet/rocker/Makefile
$(O)/kernel/drivers/net/ethernet/builtin.a: $(target-kernel-drivers-net-ethernet)
target-kernel-drivers-net += $(O)/kernel/drivers/net/ethernet/builtin.a
