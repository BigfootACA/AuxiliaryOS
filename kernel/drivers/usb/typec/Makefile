include $(if $(CONFIG_USB_TYPEC_SWITCH),$(TOPDIR)/kernel/drivers/usb/typec/switch/Makefile)
include $(TOPDIR)/kernel/drivers/usb/typec/core/Makefile
include $(TOPDIR)/kernel/drivers/usb/typec/tcpm/Makefile
include $(if $(CONFIG_USB_TYPEC_QCOM),$(TOPDIR)/kernel/drivers/usb/typec/qcom-pmic-typec/Makefile)
include $(if $(CONFIG_USB_TYPEC_FUSB302),$(TOPDIR)/kernel/drivers/usb/typec/fusb302/Makefile)
target-kernel-drivers-usb-typec += $(target-kernel-drivers-usb-typec-core)
target-kernel-drivers-usb-typec += $(target-kernel-drivers-usb-typec-tcpm)
target-kernel-drivers-usb-typec += $(target-kernel-drivers-usb-typec-qcom-pmic-typec)
target-kernel-drivers-usb-typec += $(target-kernel-drivers-usb-typec-fusb302)
target-kernel-drivers-usb-typec += $(target-kernel-drivers-usb-typec-switch)
target-kernel-drivers-usb-typec += $(O)/kernel/drivers/usb/typec/role.c.o
obj-y :=
obj-$(CONFIG_USB_TYPEC_QCOM) += qcom-qpnp-pdphy-role.c.o
target-kernel-drivers-usb-typec := $(target-kernel-drivers-usb-typec) $(addprefix $(O)/kernel/drivers/usb/typec/,$(obj-y))
