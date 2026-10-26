target-kernel-drivers-bus += $(O)/kernel/drivers/bus/bus.c.o
target-kernel-drivers-bus += $(O)/kernel/drivers/bus/simple-bus.c.o
target-kernel-drivers-bus += $(O)/kernel/drivers/bus/amba.c.o
include $(if $(CONFIG_MHI_BUS),$(TOPDIR)/kernel/drivers/bus/mhi/host/Makefile)
$(O)/kernel/drivers/bus/builtin.a: $(target-kernel-drivers-bus)
target-kernel-drivers += $(O)/kernel/drivers/bus/builtin.a
