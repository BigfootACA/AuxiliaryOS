include $(TOPDIR)/kernel/drivers/pci/qemu/Makefile
target-kernel-drivers-pci += $(O)/kernel/drivers/pci/core.c.o
target-kernel-drivers-pci += $(O)/kernel/drivers/pci/handoff.c.o
target-kernel-drivers-pci += $(O)/kernel/drivers/pci/config.c.o
target-kernel-drivers-pci += $(O)/kernel/drivers/pci/probe.c.o
target-kernel-drivers-pci += $(O)/kernel/drivers/pci/resource.c.o
target-kernel-drivers-pci += $(O)/kernel/drivers/pci/bridge.c.o
target-kernel-drivers-pci += $(O)/kernel/drivers/pci/of.c.o
target-kernel-drivers-pci += $(O)/kernel/drivers/pci/msi.c.o
target-kernel-drivers-pci += $(O)/kernel/drivers/pci/gic-v2m.c.o
target-kernel-drivers-pci += $(O)/kernel/drivers/pci/ecam.c.o
target-kernel-drivers-pci += $(O)/kernel/drivers/pci/brcmstb.c.o
target-kernel-drivers-pci += $(O)/kernel/drivers/pci/config-user.c.o
target-kernel-drivers-pci += $(O)/kernel/drivers/pci/selftest.c.o
$(O)/kernel/drivers/pci/builtin.a: $(target-kernel-drivers-pci)
target-kernel-drivers += $(O)/kernel/drivers/pci/builtin.a
