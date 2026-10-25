# Driver callbacks share one signature; most use only part of it.
target-flags-kernel-drivers-base-acpi-dt += -Wno-unused-parameter
target-kernel-drivers-base-acpi-dt += $(O)/kernel/drivers/base/acpi/dt/fdt.c.o
target-kernel-drivers-base-acpi-dt += $(O)/kernel/drivers/base/acpi/dt/downstream.c.o
target-kernel-drivers-base-acpi-dt += $(O)/kernel/drivers/base/acpi/dt/namespace.c.o
target-kernel-drivers-base-acpi-dt += $(O)/kernel/drivers/base/acpi/dt/topology.c.o
target-kernel-drivers-base-acpi-dt += $(O)/kernel/drivers/base/acpi/dt/dispatch.c.o
target-kernel-drivers-base-acpi-dt += $(O)/kernel/drivers/base/acpi/dt/driver-ops.c.o
target-kernel-drivers-base-acpi-dt += $(O)/kernel/drivers/base/acpi/dt/list.c.o
target-kernel-drivers-base-acpi-dt += $(O)/kernel/drivers/base/acpi/dt/common.c.o
target-kernel-drivers-base-acpi-dt += $(O)/kernel/drivers/base/acpi/dt/resource.c.o
target-kernel-drivers-base-acpi-dt += $(O)/kernel/drivers/base/acpi/dt/lpi.c.o
target-kernel-drivers-base-acpi-dt += $(O)/kernel/drivers/base/acpi/dt/cpu.c.o
target-kernel-drivers-base-acpi-dt += $(O)/kernel/drivers/base/acpi/dt/arch.c.o
target-kernel-drivers-base-acpi-dt += $(O)/kernel/drivers/base/acpi/dt/iort.c.o
target-kernel-drivers-base-acpi-dt += $(O)/kernel/drivers/base/acpi/dt/pptt.c.o
target-kernel-drivers-base-acpi-dt += $(O)/kernel/drivers/base/acpi/dt/dbg2.c.o
target-kernel-drivers-base-acpi-dt += $(O)/kernel/drivers/base/acpi/dt/provider.c.o
include $(TOPDIR)/kernel/drivers/base/acpi/dt/qcom/Makefile
target-kernel-drivers-base-acpi-dt += $(target-kernel-drivers-base-acpi-dt-qcom)
$(O)/kernel/drivers/base/acpi/dt/builtin.a: $(target-kernel-drivers-base-acpi-dt)
target-kernel-drivers-base-acpi += $(O)/kernel/drivers/base/acpi/dt/builtin.a
