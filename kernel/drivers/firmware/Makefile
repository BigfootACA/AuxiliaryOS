include $(TOPDIR)/kernel/drivers/firmware/psci/Makefile
target-kernel-drivers-firmware += $(O)/kernel/drivers/firmware/msm_pshold.c.o
target-kernel-drivers-firmware += $(O)/kernel/drivers/firmware/qemu-fwcfg.c.o
$(O)/kernel/drivers/firmware/builtin.a: $(target-kernel-drivers-firmware)
target-kernel-drivers += $(O)/kernel/drivers/firmware/builtin.a
