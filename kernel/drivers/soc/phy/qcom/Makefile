target-kernel-drivers-soc-phy-qcom += $(O)/kernel/drivers/soc/phy/qcom/qcom-qusb2.c.o
target-kernel-drivers-soc-phy-qcom += $(O)/kernel/drivers/soc/phy/qcom/qcom-snps-femto-v2.c.o
target-kernel-drivers-soc-phy-qcom += $(O)/kernel/drivers/soc/phy/qcom/qcom-eusb2-repeater.c.o
target-kernel-drivers-soc-phy-qcom += $(O)/kernel/drivers/soc/phy/qcom/qcom-m31-eusb2.c.o
target-kernel-drivers-soc-phy-qcom += $(O)/kernel/drivers/soc/phy/qcom/qcom-snps-eusb2.c.o
ifeq ($(CONFIG_PHY_QCOM_USB_HS),y)
target-kernel-drivers-soc-phy-qcom += $(O)/kernel/drivers/soc/phy/qcom/qcom-usb-hs.c.o
endif
ifneq ($(filter arm arm64,$(ARCH)),)
include $(TOPDIR)/kernel/drivers/soc/phy/qcom/qcom-dsi-phy/Makefile
include $(TOPDIR)/kernel/drivers/soc/phy/qcom/qcom-edp/Makefile
include $(TOPDIR)/kernel/drivers/soc/phy/qcom/qcom-qmp-usb/Makefile
include $(TOPDIR)/kernel/drivers/soc/phy/qcom/qcom-qmp-usbc/Makefile
include $(TOPDIR)/kernel/drivers/soc/phy/qcom/qcom-qmp-combo/Makefile
include $(TOPDIR)/kernel/drivers/soc/phy/qcom/qcom-qmp-pcie/Makefile
include $(TOPDIR)/kernel/drivers/soc/phy/qcom/qcom-qmp-ufs/Makefile
endif
