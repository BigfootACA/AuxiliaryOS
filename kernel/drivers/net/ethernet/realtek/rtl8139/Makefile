target-kernel-drivers-net-ethernet-realtek-rtl8139 += $(O)/kernel/drivers/net/ethernet/realtek/rtl8139/hardware.c.o
target-kernel-drivers-net-ethernet-realtek-rtl8139 += $(O)/kernel/drivers/net/ethernet/realtek/rtl8139/rtl8139-driver.c.o
ifeq ($(CONFIG_RTL8139),m)
module-names += rtl8139
module-objects-rtl8139 := $(target-kernel-drivers-net-ethernet-realtek-rtl8139)
target-kernel-drivers-net-ethernet-realtek-rtl8139 :=
target-flags-kernel-drivers-net-ethernet-realtek-rtl8139 += -DMODULE -fno-lto -mcmodel=large
endif
