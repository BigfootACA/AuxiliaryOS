target-kernel-drivers-clock += $(O)/kernel/drivers/clock/clock.c.o
target-kernel-drivers-clock += $(O)/kernel/drivers/clock/generic.c.o
target-kernel-drivers-clock += $(O)/kernel/drivers/clock/fixed.c.o
target-kernel-drivers-clock += $(O)/kernel/drivers/clock/selftest.c.o
target-kernel-drivers-clock += $(O)/kernel/drivers/clock/bcm2835.c.o
target-kernel-drivers-clock += $(O)/kernel/drivers/clock/bcm2711-dvp.c.o
target-kernel-drivers-clock += $(O)/kernel/drivers/clock/rpi-firmware.c.o
include $(TOPDIR)/kernel/drivers/clock/sunxi/Makefile
$(O)/kernel/drivers/clock/builtin.a: $(target-kernel-drivers-clock)
target-kernel-drivers += $(O)/kernel/drivers/clock/builtin.a
