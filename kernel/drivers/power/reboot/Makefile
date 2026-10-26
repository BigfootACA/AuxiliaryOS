target-kernel-drivers-power-reboot += $(if $(CONFIG_REBOOT_QCOM),$(O)/kernel/drivers/power/reboot/msm-pshold.c.o)
target-kernel-drivers-power-reboot += $(if $(CONFIG_NVMEM_REBOOT_MODE),$(O)/kernel/drivers/power/reboot/nvmem-reboot-mode.c.o)
target-kernel-drivers-power-reboot += $(if $(CONFIG_REBOOT_QCOM),$(O)/kernel/drivers/power/reboot/qcom-pon.c.o)
target-kernel-drivers-power-reboot += $(if $(CONFIG_REBOOT_QCOM),$(O)/kernel/drivers/power/reboot/msm-imem.c.o)
$(O)/kernel/drivers/power/reboot/builtin.a: $(target-kernel-drivers-power-reboot)
target-kernel-drivers-power += $(O)/kernel/drivers/power/reboot/builtin.a
