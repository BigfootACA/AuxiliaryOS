include $(TOPDIR)/kernel/drivers/usb/host/xhci-hcd/Makefile
include $(TOPDIR)/kernel/drivers/usb/host/xhci-transfer/Makefile
include $(TOPDIR)/kernel/drivers/usb/host/ehci-hcd/Makefile
include $(TOPDIR)/kernel/drivers/usb/host/ohci-hcd/Makefile
include $(TOPDIR)/kernel/drivers/usb/host/uhci-hcd/Makefile
target-kernel-drivers-usb-host += $(target-kernel-drivers-usb-host-xhci-hcd)
target-kernel-drivers-usb-host += $(target-kernel-drivers-usb-host-xhci-transfer)
target-kernel-drivers-usb-host += $(target-kernel-drivers-usb-host-ehci-hcd)
target-kernel-drivers-usb-host += $(target-kernel-drivers-usb-host-ohci-hcd)
target-kernel-drivers-usb-host += $(target-kernel-drivers-usb-host-uhci-hcd)
target-kernel-drivers-usb-host += $(O)/kernel/drivers/usb/host/hcd-platform.c.o
target-kernel-drivers-usb-host += $(O)/kernel/drivers/usb/host/xhci-mem.c.o
target-kernel-drivers-usb-host += $(O)/kernel/drivers/usb/host/xhci-endpoint.c.o
target-kernel-drivers-usb-host += $(O)/kernel/drivers/usb/host/xhci-streams.c.o
target-kernel-drivers-usb-host += $(O)/kernel/drivers/usb/host/xhci-ring.c.o
target-kernel-drivers-usb-host += $(if $(CONFIG_USB_HCD_PLATFORM),$(O)/kernel/drivers/usb/host/xhci-platform.c.o)
target-kernel-drivers-usb-host += $(O)/kernel/drivers/usb/host/xhci-pci.c.o
target-kernel-drivers-usb-host += $(if $(CONFIG_USB_HCD_PLATFORM),$(O)/kernel/drivers/usb/host/ehci-platform.c.o)
target-kernel-drivers-usb-host += $(O)/kernel/drivers/usb/host/ehci-pci.c.o
target-kernel-drivers-usb-host += $(if $(CONFIG_USB_HCD_PLATFORM),$(O)/kernel/drivers/usb/host/ohci-platform.c.o)
target-kernel-drivers-usb-host += $(O)/kernel/drivers/usb/host/ohci-pci.c.o
target-kernel-drivers-usb-host += $(O)/kernel/drivers/usb/host/uhci-pci.c.o
