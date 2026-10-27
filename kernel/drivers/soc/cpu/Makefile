target-kernel-drivers-soc-cpu += $(O)/kernel/drivers/soc/cpu/cpu.c.o
target-kernel-drivers-soc-cpu += $(O)/kernel/drivers/soc/cpu/cpu-power.c.o
include $(TOPDIR)/kernel/drivers/soc/cpu/cpufreq/Makefile
target-kernel-drivers-soc-cpu += $(O)/kernel/drivers/soc/cpu/cpufreq/builtin.a
include $(if $(CONFIG_CPUFREQ_DT),$(TOPDIR)/kernel/drivers/soc/cpu/cpufreq-dt/Makefile)
include $(if $(CONFIG_QCOM_CPUFREQ_HW),$(TOPDIR)/kernel/drivers/soc/cpu/qcom-cpufreq-hw/Makefile)
obj-y :=
obj-$(CONFIG_CPUFREQ_DT) += cpufreq-dt/builtin.a
obj-$(CONFIG_QCOM_CPUFREQ_HW) += qcom-cpufreq-hw/builtin.a
target-kernel-drivers-soc-cpu += $(addprefix $(O)/kernel/drivers/soc/cpu/,$(obj-y))
ifneq ($(filter arm arm64,$(ARCH)),)
target-kernel-drivers-soc-cpu += $(O)/kernel/drivers/soc/cpu/psci-cpu.c.o
target-kernel-drivers-soc-cpu += $(O)/kernel/drivers/soc/cpu/spin-table.c.o
endif
$(O)/kernel/drivers/soc/cpu/builtin.a: $(target-kernel-drivers-soc-cpu)
target-kernel-drivers-soc += $(O)/kernel/drivers/soc/cpu/builtin.a
