target-kernel-drivers-base += $(O)/kernel/drivers/base/device-serial.c.o
target-kernel-drivers-base += $(O)/kernel/drivers/base/driver.c.o
target-kernel-drivers-base += $(O)/kernel/drivers/base/device.c.o
target-kernel-drivers-base += $(O)/kernel/drivers/base/device-links.c.o
target-kernel-drivers-base += $(O)/kernel/drivers/base/sync-state.c.o
target-kernel-drivers-base += $(O)/kernel/drivers/base/bus.c.o
target-kernel-drivers-base += $(O)/kernel/drivers/base/bus-resources.c.o
target-kernel-drivers-base += $(O)/kernel/drivers/base/mfd.c.o
target-kernel-drivers-base += $(O)/kernel/drivers/base/observation.c.o
target-kernel-drivers-base += $(O)/kernel/drivers/base/pm.c.o
target-kernel-drivers-base += $(O)/kernel/drivers/base/root.c.o
include $(TOPDIR)/kernel/drivers/base/of/Makefile
include $(TOPDIR)/kernel/drivers/base/fwnode/Makefile
include $(TOPDIR)/kernel/drivers/base/dma/Makefile
ifneq ($(filter-out riscv64 riscv32,$(ARCH)),)
include $(TOPDIR)/kernel/drivers/base/acpi/Makefile
endif
target-kernel-drivers-base += $(O)/kernel/drivers/base/fdt.c.o
target-kernel-drivers-base += $(O)/kernel/drivers/base/mem.c.o
target-kernel-drivers-base += $(O)/kernel/drivers/base/log.c.o
target-kernel-drivers-base += $(O)/kernel/drivers/base/regmap.c.o
target-kernel-drivers-base += $(O)/kernel/drivers/base/genalloc.c.o
$(O)/kernel/drivers/base/builtin.a: $(target-kernel-drivers-base)
target-kernel-drivers += $(O)/kernel/drivers/base/builtin.a
