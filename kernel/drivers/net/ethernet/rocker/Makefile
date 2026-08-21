target-kernel-drivers-net-ethernet-rocker += \
	$(O)/kernel/drivers/net/ethernet/rocker/driver.c.o \
	$(O)/kernel/drivers/net/ethernet/rocker/rings.c.o \
	$(O)/kernel/drivers/net/ethernet/rocker/tlv.c.o

$(O)/kernel/drivers/net/ethernet/rocker/builtin.a: \
	$(target-kernel-drivers-net-ethernet-rocker)

target-kernel-drivers-net-ethernet += \
	$(O)/kernel/drivers/net/ethernet/rocker/builtin.a

target-kernel-drivers += \
	$(O)/kernel/drivers/net/ethernet/rocker/builtin.a
