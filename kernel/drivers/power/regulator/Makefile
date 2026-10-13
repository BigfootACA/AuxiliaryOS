include $(TOPDIR)/kernel/drivers/power/regulator/core/Makefile
include $(TOPDIR)/kernel/drivers/power/regulator/axp20x/Makefile
include $(TOPDIR)/kernel/drivers/power/regulator/axp313a/Makefile
include $(TOPDIR)/kernel/drivers/power/regulator/qcom/Makefile
include $(TOPDIR)/kernel/drivers/power/regulator/rk8xx/Makefile
target-kernel-drivers-power-regulator += $(O)/kernel/drivers/power/regulator/fan53555.c.o
target-kernel-drivers-power-regulator += $(O)/kernel/drivers/power/regulator/sy8106a.c.o
target-kernel-drivers-power-regulator += $(O)/kernel/drivers/power/regulator/rk8xx/builtin.a
target-kernel-drivers-power-regulator += $(O)/kernel/drivers/power/regulator/fixed-regulator.c.o
target-kernel-drivers-power-regulator += $(O)/kernel/drivers/power/regulator/virtual-regulator.c.o
target-kernel-drivers-power-regulator += $(O)/kernel/drivers/power/regulator/qcom/builtin.a
$(O)/kernel/drivers/power/regulator/builtin.a: $(target-kernel-drivers-power-regulator)
target-kernel-drivers-power += $(O)/kernel/drivers/power/regulator/builtin.a
