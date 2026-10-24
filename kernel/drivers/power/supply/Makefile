target-kernel-drivers-power-supply += $(O)/kernel/drivers/power/supply/supply.c.o
target-kernel-drivers-power-supply += $(O)/kernel/drivers/power/supply/supply-sysfs.c.o
target-kernel-drivers-power-supply += $(O)/kernel/drivers/power/supply/bq27xxx.c.o
target-kernel-drivers-power-supply += $(O)/kernel/drivers/power/supply/qcom-coincell-power.c.o
target-kernel-drivers-power-supply += $(O)/kernel/drivers/power/supply/qcom-pmi8998-charger.c.o
target-kernel-drivers-power-supply += $(O)/kernel/drivers/power/supply/qcom-fg.c.o
target-kernel-drivers-power-supply += $(O)/kernel/drivers/power/supply/qcom-smb1355.c.o
target-kernel-drivers-power-supply += $(O)/kernel/drivers/power/supply/idt-p9220.c.o
target-kernel-drivers-power-supply += $(O)/kernel/drivers/power/supply/sc8541.c.o
target-kernel-drivers-power-supply += $(O)/kernel/drivers/power/supply/sc96231.c.o
include $(TOPDIR)/kernel/drivers/power/supply/qcom-battmgr/Makefile
target-kernel-drivers-power-supply += $(O)/kernel/drivers/power/supply/qcom-battmgr/builtin.a
include $(TOPDIR)/kernel/drivers/power/supply/rk8xx-charger/Makefile
target-kernel-drivers-power-supply += $(O)/kernel/drivers/power/supply/rk8xx-charger/builtin.a
include $(TOPDIR)/kernel/drivers/power/supply/xiaomi-mca/Makefile
target-kernel-drivers-power-supply += $(O)/kernel/drivers/power/supply/xiaomi-mca/builtin.a
$(O)/kernel/drivers/power/supply/builtin.a: $(target-kernel-drivers-power-supply)
target-kernel-drivers-power += $(O)/kernel/drivers/power/supply/builtin.a
