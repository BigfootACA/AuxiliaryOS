include $(TOPDIR)/kernel/drivers/net/mdio/Makefile
include $(TOPDIR)/kernel/drivers/net/pcs/Makefile
include $(TOPDIR)/kernel/drivers/net/phy/Makefile
include $(if $(CONFIG_NET_ETHERNET),$(TOPDIR)/kernel/drivers/net/ethernet/Makefile)
include $(if $(CONFIG_VIRTIO_NET),$(TOPDIR)/kernel/drivers/net/virtio/Makefile)
include $(if $(CONFIG_QCOM_IPA),$(TOPDIR)/kernel/drivers/net/ipa/Makefile)
include $(if $(CONFIG_USB_NET),$(TOPDIR)/kernel/drivers/net/usb/Makefile)
include $(if $(CONFIG_CAN_DEV),$(TOPDIR)/kernel/drivers/net/can/Makefile)
include $(TOPDIR)/kernel/drivers/net/wireless/Makefile
$(O)/kernel/drivers/net/builtin.a: $(target-kernel-drivers-net)
target-kernel-drivers += $(O)/kernel/drivers/net/builtin.a
