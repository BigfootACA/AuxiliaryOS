target-kernel-drivers-net-ethernet-amd-pcnet += $(O)/kernel/drivers/net/ethernet/amd/pcnet/hardware.c.o
target-kernel-drivers-net-ethernet-amd-pcnet += $(O)/kernel/drivers/net/ethernet/amd/pcnet/pcnet-driver.c.o
$(O)/kernel/drivers/net/ethernet/amd/pcnet/builtin.a: $(target-kernel-drivers-net-ethernet-amd-pcnet)
ifeq ($(CONFIG_PCNET32),y)
target-kernel-drivers-net-ethernet-amd += $(O)/kernel/drivers/net/ethernet/amd/pcnet/builtin.a
else ifeq ($(CONFIG_PCNET32),m)
module-names += pcnet32
module-objects-pcnet32 := $(target-kernel-drivers-net-ethernet-amd-pcnet)
target-flags-kernel-drivers-net-ethernet-amd-pcnet += -DMODULE -fno-lto -mcmodel=large
endif
