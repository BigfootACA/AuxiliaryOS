target-kernel-drivers-base += $(O)/kernel/drivers/base/serial.c.o
target-kernel-drivers-base += $(O)/kernel/drivers/base/driver.c.o
target-kernel-drivers-base += $(O)/kernel/drivers/base/device.c.o
target-kernel-drivers-base += $(O)/kernel/drivers/base/observation.c.o
target-kernel-drivers-base += $(O)/kernel/drivers/base/root.c.o
target-kernel-drivers-base += $(O)/kernel/drivers/base/of.c.o
include $(TOPDIR)/kernel/drivers/base/dma/Makefile
include $(TOPDIR)/kernel/drivers/base/acpi/Makefile
target-kernel-drivers-base += $(O)/kernel/drivers/base/fdt.c.o
target-kernel-drivers-base += $(O)/kernel/drivers/base/selftest.c.o
target-kernel-drivers-base += $(O)/kernel/drivers/base/mem.c.o
target-kernel-drivers-base += $(O)/kernel/drivers/base/log.c.o
$(O)/kernel/drivers/base/builtin.a: $(target-kernel-drivers-base)
target-kernel-drivers += $(O)/kernel/drivers/base/builtin.a
