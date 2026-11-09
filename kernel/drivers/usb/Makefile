include $(TOPDIR)/kernel/drivers/usb/core/Makefile
include $(if $(CONFIG_USB_GADGET),$(TOPDIR)/kernel/drivers/usb/gadget/Makefile)
include $(TOPDIR)/kernel/drivers/usb/hub/Makefile
include $(TOPDIR)/kernel/drivers/usb/role-gpio/Makefile
include $(TOPDIR)/kernel/drivers/usb/typec/Makefile
include $(if $(CONFIG_USB_ULPI),$(TOPDIR)/kernel/drivers/usb/ulpi/Makefile)
include $(if $(CONFIG_USB_CHIPIDEA),$(TOPDIR)/kernel/drivers/usb/chipidea/Makefile)
include $(if $(CONFIG_USB_DWC3),$(TOPDIR)/kernel/drivers/usb/dwc3/Makefile)
include $(if $(CONFIG_USB_MUSB),$(TOPDIR)/kernel/drivers/usb/musb/Makefile)
include $(TOPDIR)/kernel/drivers/usb/host/Makefile
target-kernel-drivers-usb += $(target-kernel-drivers-usb-core)
target-kernel-drivers-usb += $(target-kernel-drivers-usb-gadget)
target-kernel-drivers-usb += $(target-kernel-drivers-usb-hub)
target-kernel-drivers-usb += $(target-kernel-drivers-usb-typec)
target-kernel-drivers-usb += $(target-kernel-drivers-usb-ulpi)
target-kernel-drivers-usb += $(target-kernel-drivers-usb-chipidea)
target-kernel-drivers-usb += $(target-kernel-drivers-usb-dwc3)
target-kernel-drivers-usb += $(target-kernel-drivers-usb-musb)
target-kernel-drivers-usb += $(target-kernel-drivers-usb-host)
$(O)/kernel/drivers/usb/builtin.a: $(target-kernel-drivers-usb)
target-kernel-drivers += $(O)/kernel/drivers/usb/builtin.a
