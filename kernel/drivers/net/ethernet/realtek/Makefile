include $(TOPDIR)/kernel/drivers/net/ethernet/realtek/rtl8139/Makefile
include $(TOPDIR)/kernel/drivers/net/ethernet/realtek/r8169/Makefile
target-kernel-drivers-net-ethernet-realtek += $(target-kernel-drivers-net-ethernet-realtek-rtl8139)
target-kernel-drivers-net-ethernet-realtek += $(target-kernel-drivers-net-ethernet-realtek-r8169)
$(O)/kernel/drivers/net/ethernet/realtek/builtin.a: $(target-kernel-drivers-net-ethernet-realtek)
target-kernel-drivers-net-ethernet += $(O)/kernel/drivers/net/ethernet/realtek/builtin.a
