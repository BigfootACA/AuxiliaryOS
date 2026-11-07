ifneq ($(filter arm arm64,$(ARCH)),)
include $(TOPDIR)/kernel/drivers/soc/firmware/psci/Makefile
endif
include $(if $(CONFIG_QCOM_SOC),$(TOPDIR)/kernel/drivers/soc/firmware/qcom-scm/Makefile)
include $(if $(CONFIG_QCOM_SOC),$(TOPDIR)/kernel/drivers/soc/firmware/qcom-qtee/Makefile)
include $(if $(CONFIG_ARM_SCMI),$(TOPDIR)/kernel/drivers/soc/firmware/scmi-smc/Makefile)
target-kernel-drivers-soc-firmware += $(O)/kernel/drivers/soc/firmware/loader.c.o
target-kernel-drivers-soc-firmware += $(O)/kernel/drivers/soc/firmware/partition.c.o
target-kernel-drivers-soc-firmware += $(O)/kernel/drivers/soc/firmware/qemu-fwcfg.c.o
obj-y :=
ifneq ($(filter arm arm64,$(ARCH)),)
obj-$(CONFIG_QCOM_SOC) += qcom-qsee-log.c.o
endif
target-kernel-drivers-soc-firmware += $(addprefix $(O)/kernel/drivers/soc/firmware/,$(obj-y))
target-kernel-drivers-soc-firmware += $(target-kernel-drivers-soc-firmware-psci)
target-kernel-drivers-soc-firmware += $(target-kernel-drivers-soc-firmware-qcom-scm)
target-kernel-drivers-soc-firmware += $(target-kernel-drivers-soc-firmware-scmi-smc)
$(O)/kernel/drivers/soc/firmware/builtin.a: $(target-kernel-drivers-soc-firmware)
target-kernel-drivers-soc += $(O)/kernel/drivers/soc/firmware/builtin.a
