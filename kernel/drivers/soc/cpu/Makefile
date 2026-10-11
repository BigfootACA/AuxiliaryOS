target-kernel-drivers-soc-cpu += $(O)/kernel/drivers/soc/cpu/cpu.c.o
target-kernel-drivers-soc-cpu += $(O)/kernel/drivers/soc/cpu/cpu-power.c.o
include $(TOPDIR)/kernel/drivers/soc/cpu/cpufreq/Makefile
target-kernel-drivers-soc-cpu += $(O)/kernel/drivers/soc/cpu/cpufreq/builtin.a
include $(TOPDIR)/kernel/drivers/soc/cpu/cpufreq-dt/Makefile
target-kernel-drivers-soc-cpu += $(O)/kernel/drivers/soc/cpu/cpufreq-dt/builtin.a
include $(TOPDIR)/kernel/drivers/soc/cpu/qcom-cpufreq-hw/Makefile
target-kernel-drivers-soc-cpu += $(O)/kernel/drivers/soc/cpu/qcom-cpufreq-hw/builtin.a
target-kernel-drivers-soc-cpu += $(O)/kernel/drivers/soc/cpu/psci-cpu.c.o
target-kernel-drivers-soc-cpu += $(O)/kernel/drivers/soc/cpu/spin-table.c.o
$(O)/kernel/drivers/soc/cpu/builtin.a: $(target-kernel-drivers-soc-cpu)
target-kernel-drivers-soc += $(O)/kernel/drivers/soc/cpu/builtin.a
