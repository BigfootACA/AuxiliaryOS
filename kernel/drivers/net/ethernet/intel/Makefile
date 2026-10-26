include $(if $(CONFIG_E1000),$(TOPDIR)/kernel/drivers/net/ethernet/intel/e1000/Makefile)
include $(if $(CONFIG_E1000E),$(TOPDIR)/kernel/drivers/net/ethernet/intel/e1000e/Makefile)
include $(if $(CONFIG_IGB),$(TOPDIR)/kernel/drivers/net/ethernet/intel/igb/Makefile)
include $(if $(CONFIG_E100),$(TOPDIR)/kernel/drivers/net/ethernet/intel/e100/Makefile)
$(O)/kernel/drivers/net/ethernet/intel/builtin.a: $(target-kernel-drivers-net-ethernet-intel)
target-kernel-drivers-net-ethernet += $(O)/kernel/drivers/net/ethernet/intel/builtin.a
