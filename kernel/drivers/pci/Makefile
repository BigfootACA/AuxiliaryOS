include $(if $(CONFIG_PCI_BRCMSTB),$(TOPDIR)/kernel/drivers/pci/brcmstb/Makefile)
include $(if $(CONFIG_PCI_QCOM),$(TOPDIR)/kernel/drivers/pci/qcom-dw/Makefile)
include $(if $(CONFIG_PCI_ENDPOINT),$(TOPDIR)/kernel/drivers/pci/endpoint/Makefile)
include $(if $(CONFIG_PCI_ENDPOINT),$(TOPDIR)/kernel/drivers/pci/dwc-ep/Makefile)
include $(TOPDIR)/kernel/drivers/pci/qemu/Makefile
include $(if $(CONFIG_PCI_ROCKCHIP),$(TOPDIR)/kernel/drivers/pci/rockchip-axi/Makefile)
include $(if $(CONFIG_PCI_ROCKCHIP),$(TOPDIR)/kernel/drivers/pci/rockchip-dw/Makefile)
target-kernel-drivers-pci += $(O)/kernel/drivers/pci/core.c.o
target-kernel-drivers-pci += $(O)/kernel/drivers/pci/function.c.o
target-kernel-drivers-pci += $(O)/kernel/drivers/pci/pwrctrl/core.c.o
target-kernel-drivers-pci += $(if $(CONFIG_PCI_TC956X),$(O)/kernel/drivers/pci/pwrctrl/tc9563.c.o)
target-kernel-drivers-pci += $(if $(CONFIG_PCI_TC956X),$(O)/kernel/drivers/pci/pwrctrl/tc9563-of.c.o)
target-kernel-drivers-pci += $(if $(CONFIG_PCI_PWRCTRL_QCOM),$(O)/kernel/drivers/pci/pwrctrl/qcom-wcn.c.o)
target-kernel-drivers-pci += $(if $(CONFIG_PCI_PWRCTRL_QCOM),$(O)/kernel/drivers/pci/pwrctrl/qcom-wcn-of.c.o)
target-kernel-drivers-pci += $(if $(CONFIG_PCI_TC956X),$(O)/kernel/drivers/pci/tc956x/common.c.o)
target-kernel-drivers-pci += $(if $(CONFIG_PCI_TC956X),$(O)/kernel/drivers/pci/tc956x/msigen.c.o)
target-kernel-drivers-pci += $(O)/kernel/drivers/pci/route-test.c.o
target-kernel-drivers-pci += $(O)/kernel/drivers/pci/handoff.c.o
target-kernel-drivers-pci += $(O)/kernel/drivers/pci/config.c.o
target-kernel-drivers-pci += $(O)/kernel/drivers/pci/probe.c.o
target-kernel-drivers-pci += $(O)/kernel/drivers/pci/rrs.c.o
target-kernel-drivers-pci += $(O)/kernel/drivers/pci/link.c.o
target-kernel-drivers-pci += $(O)/kernel/drivers/pci/resource.c.o
target-kernel-drivers-pci += $(O)/kernel/drivers/pci/bridge.c.o
target-kernel-drivers-pci += $(O)/kernel/drivers/pci/pci-of.c.o
target-kernel-drivers-pci += $(O)/kernel/drivers/pci/msi.c.o
target-kernel-drivers-pci += $(O)/kernel/drivers/pci/ecam.c.o
target-kernel-drivers-pci += $(O)/kernel/drivers/pci/config-user.c.o
target-kernel-drivers-pci += $(O)/kernel/drivers/pci/ipcbus.c.o
$(O)/kernel/drivers/pci/builtin.a: $(target-kernel-drivers-pci)
target-kernel-drivers += $(O)/kernel/drivers/pci/builtin.a
