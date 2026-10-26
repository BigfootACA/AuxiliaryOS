target-kernel-drivers-net-ethernet-intel-e100 += $(O)/kernel/drivers/net/ethernet/intel/e100/hardware.c.o
target-kernel-drivers-net-ethernet-intel-e100 += $(O)/kernel/drivers/net/ethernet/intel/e100/driver.c.o
$(O)/kernel/drivers/net/ethernet/intel/e100/builtin.a: $(target-kernel-drivers-net-ethernet-intel-e100)
ifeq ($(CONFIG_E100),y)
target-kernel-drivers-net-ethernet-intel += $(O)/kernel/drivers/net/ethernet/intel/e100/builtin.a
else ifeq ($(CONFIG_E100),m)
module-names += e100
module-objects-e100 := $(target-kernel-drivers-net-ethernet-intel-e100)
target-flags-kernel-drivers-net-ethernet-intel-e100 += -DMODULE -fno-lto -mcmodel=large
endif
