target-kernel-drivers-base-acpi += $(O)/kernel/drivers/base/acpi/irq-spec.c.o
target-kernel-drivers-base-acpi += $(O)/kernel/drivers/base/acpi/arm-cpus.c.o
target-kernel-drivers-base-acpi += $(O)/kernel/drivers/base/acpi/arm-timer.c.o
target-kernel-drivers-base-acpi += $(O)/kernel/drivers/base/acpi/gic.c.o
target-kernel-drivers-base-acpi += $(O)/kernel/drivers/base/acpi/pl01x.c.o
target-kernel-drivers-base-acpi += $(O)/kernel/drivers/base/acpi/psci.c.o
target-kernel-drivers-base-acpi += $(O)/kernel/drivers/base/acpi/pci-ecam.c.o
target-kernel-drivers-base-acpi += $(O)/kernel/drivers/base/acpi/arm-pmu.c.o
target-kernel-drivers-base-acpi += $(O)/kernel/drivers/base/acpi/machine.c.o
include $(TOPDIR)/kernel/drivers/base/acpi/dt/Makefile
$(O)/kernel/drivers/base/acpi/builtin.a: $(target-kernel-drivers-base-acpi)
target-kernel-drivers-base += $(O)/kernel/drivers/base/acpi/builtin.a
