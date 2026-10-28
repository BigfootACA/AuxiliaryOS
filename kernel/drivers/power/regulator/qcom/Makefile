include $(TOPDIR)/kernel/drivers/power/regulator/qcom/qcom-rpmh-regulator/Makefile
include $(TOPDIR)/kernel/drivers/power/regulator/qcom/qcom-smd-regulator/Makefile
include $(TOPDIR)/kernel/drivers/power/regulator/qcom/qcom-spmi-regulator/Makefile
include $(TOPDIR)/kernel/drivers/power/regulator/qcom/qcom-labibb-regulator/Makefile
target-kernel-drivers-power-regulator-qcom += $(O)/kernel/drivers/power/regulator/qcom/qcom-rpmh-regulator/builtin.a
target-kernel-drivers-power-regulator-qcom += $(O)/kernel/drivers/power/regulator/qcom/qcom-smd-regulator/builtin.a
target-kernel-drivers-power-regulator-qcom += $(O)/kernel/drivers/power/regulator/qcom/qcom-spmi-regulator/builtin.a
target-kernel-drivers-power-regulator-qcom += $(O)/kernel/drivers/power/regulator/qcom/qcom-refgen.c.o
target-kernel-drivers-power-regulator-qcom += $(O)/kernel/drivers/power/regulator/qcom/qcom-gdsc-regulator.c.o
target-kernel-drivers-power-regulator-qcom += $(O)/kernel/drivers/power/regulator/qcom/qcom-labibb-regulator/builtin.a
target-kernel-drivers-power-regulator-qcom += $(O)/kernel/drivers/power/regulator/qcom/qcom-usb-vbus.c.o
target-kernel-drivers-power-regulator-qcom += $(O)/kernel/drivers/power/regulator/qcom/qcom-smb2-regulator.c.o
target-kernel-drivers-power-regulator-qcom += $(O)/kernel/drivers/power/regulator/qcom/qcom-stub-regulator.c.o
$(O)/kernel/drivers/power/regulator/qcom/builtin.a: $(target-kernel-drivers-power-regulator-qcom)
