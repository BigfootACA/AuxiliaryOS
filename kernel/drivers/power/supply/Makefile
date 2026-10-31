target-kernel-drivers-power-supply += $(O)/kernel/drivers/power/supply/supply.c.o
target-kernel-drivers-power-supply += $(O)/kernel/drivers/power/supply/supply-sysfs.c.o
target-kernel-drivers-power-supply += $(O)/kernel/drivers/power/supply/supply-ipcbus.c.o
include $(if $(CONFIG_CHARGER_QCOM),$(TOPDIR)/kernel/drivers/power/supply/qcom-battmgr/Makefile)
power-supply-mca := $(filter y,$(CONFIG_QCOM_SOC) $(CONFIG_CHARGER_MCA) $(CONFIG_CHARGER_SC96231))
include $(if $(power-supply-mca),$(TOPDIR)/kernel/drivers/power/supply/xiaomi-mca/Makefile)
include $(if $(CONFIG_CHARGER_RK8XX),$(TOPDIR)/kernel/drivers/power/supply/rk8xx-charger/Makefile)
target-kernel-drivers-power-supply += $(if $(CONFIG_BATTERY_BQ27XXX),$(O)/kernel/drivers/power/supply/bq27xxx.c.o)
target-kernel-drivers-power-supply += $(if $(CONFIG_CHARGER_QCOM),$(O)/kernel/drivers/power/supply/qcom-coincell-power.c.o)
target-kernel-drivers-power-supply += $(if $(CONFIG_CHARGER_QCOM),$(O)/kernel/drivers/power/supply/qcom-pmi8998-charger.c.o)
target-kernel-drivers-power-supply += $(if $(CONFIG_CHARGER_QCOM),$(O)/kernel/drivers/power/supply/qcom-fg.c.o)
target-kernel-drivers-power-supply += $(if $(CONFIG_CHARGER_QCOM),$(O)/kernel/drivers/power/supply/qcom-smb1355.c.o)
target-kernel-drivers-power-supply += $(if $(CONFIG_CHARGER_IDT_P9220),$(O)/kernel/drivers/power/supply/idt-p9220.c.o)
target-kernel-drivers-power-supply += $(if $(CONFIG_CHARGER_SC8541),$(O)/kernel/drivers/power/supply/sc8541.c.o)
target-kernel-drivers-power-supply += $(if $(CONFIG_CHARGER_SC96231),$(O)/kernel/drivers/power/supply/sc96231.c.o)
target-kernel-drivers-power-supply += $(if $(power-supply-mca),$(O)/kernel/drivers/power/supply/sc8541.c.o)
target-kernel-drivers-power-supply += $(if $(power-supply-mca),$(O)/kernel/drivers/power/supply/xiaomi-mca/builtin.a)
target-kernel-drivers-power-supply += $(if $(CONFIG_CHARGER_QCOM),$(O)/kernel/drivers/power/supply/qcom-battmgr/builtin.a)
target-kernel-drivers-power-supply += $(if $(CONFIG_CHARGER_RK8XX),$(O)/kernel/drivers/power/supply/rk8xx-charger/builtin.a)
target-kernel-drivers-power-supply += $(if $(CONFIG_CHARGER_MCA),$(O)/kernel/drivers/power/supply/xiaomi-mca/builtin.a)
$(O)/kernel/drivers/power/supply/builtin.a: $(target-kernel-drivers-power-supply)
target-kernel-drivers-power += $(O)/kernel/drivers/power/supply/builtin.a
