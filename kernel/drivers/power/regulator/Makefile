include $(TOPDIR)/kernel/drivers/power/regulator/core/Makefile
include $(if $(CONFIG_REGULATOR_AXP),$(TOPDIR)/kernel/drivers/power/regulator/axp20x/Makefile)
include $(if $(CONFIG_REGULATOR_AXP),$(TOPDIR)/kernel/drivers/power/regulator/axp313a/Makefile)
include $(if $(CONFIG_REGULATOR_QCOM),$(TOPDIR)/kernel/drivers/power/regulator/qcom/Makefile)
include $(if $(CONFIG_REGULATOR_RK8XX),$(TOPDIR)/kernel/drivers/power/regulator/rk8xx/Makefile)
target-kernel-drivers-power-regulator += $(if $(CONFIG_REGULATOR_FAN53555),$(O)/kernel/drivers/power/regulator/fan53555.c.o)
target-kernel-drivers-power-regulator += $(if $(CONFIG_REGULATOR_SY8106A),$(O)/kernel/drivers/power/regulator/sy8106a.c.o)
target-kernel-drivers-power-regulator += $(if $(CONFIG_REGULATOR_AW37503),$(O)/kernel/drivers/power/regulator/aw37503.c.o)
target-kernel-drivers-power-regulator += $(if $(CONFIG_REGULATOR_RK8XX),$(O)/kernel/drivers/power/regulator/rk8xx/builtin.a)
target-kernel-drivers-power-regulator += $(O)/kernel/drivers/power/regulator/fixed-regulator.c.o
ifneq ($(filter riscv64 riscv32,$(ARCH)),)
else
target-kernel-drivers-power-regulator += $(O)/kernel/drivers/power/regulator/fixed-regulator-acpi.c.o
endif
target-kernel-drivers-power-regulator += $(O)/kernel/drivers/power/regulator/virtual-regulator.c.o
target-kernel-drivers-power-regulator += $(if $(CONFIG_REGULATOR_QCOM),$(O)/kernel/drivers/power/regulator/qcom/builtin.a)
$(O)/kernel/drivers/power/regulator/builtin.a: $(target-kernel-drivers-power-regulator)
target-kernel-drivers-power += $(O)/kernel/drivers/power/regulator/builtin.a
