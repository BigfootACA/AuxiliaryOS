include $(TOPDIR)/kernel/drivers/soc/firmware/psci/Makefile
include $(TOPDIR)/kernel/drivers/soc/firmware/qcom-scm/Makefile
include $(TOPDIR)/kernel/drivers/soc/firmware/scmi-smc/Makefile
target-kernel-drivers-soc-firmware += $(O)/kernel/drivers/soc/firmware/loader.c.o
target-kernel-drivers-soc-firmware += $(O)/kernel/drivers/soc/firmware/qemu-fwcfg.c.o
target-kernel-drivers-soc-firmware += $(O)/kernel/drivers/soc/firmware/qcom-qsee-log.c.o
target-kernel-drivers-soc-firmware += $(target-kernel-drivers-soc-firmware-psci)
target-kernel-drivers-soc-firmware += $(target-kernel-drivers-soc-firmware-qcom-scm)
target-kernel-drivers-soc-firmware += $(target-kernel-drivers-soc-firmware-scmi-smc)
$(O)/kernel/drivers/soc/firmware/builtin.a: $(target-kernel-drivers-soc-firmware)
target-kernel-drivers-soc += $(O)/kernel/drivers/soc/firmware/builtin.a
