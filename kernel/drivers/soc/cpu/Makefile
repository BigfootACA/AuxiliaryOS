target-kernel-drivers-soc-cpu += $(O)/kernel/drivers/soc/cpu/cpu.c.o
target-kernel-drivers-soc-cpu += $(O)/kernel/drivers/soc/cpu/cpu-power.c.o
# The global CPU maps are shared through a forward declaration and their
# page-aligned definition; keep this ABI boundary native for GCC LTO.
cpu-map-sources := $(shell grep -rl 'cpus_\(virt\|phys\)_map' \
	$(TOPDIR)/kernel --include='*.c')
$(foreach source,$(cpu-map-sources),$(eval target-flags-$(subst /,-,$(patsubst $(TOPDIR)/%,%,$(source))).o += -fno-lto))
include $(TOPDIR)/kernel/drivers/soc/cpu/cpufreq/Makefile
target-kernel-drivers-soc-cpu += $(O)/kernel/drivers/soc/cpu/cpufreq/builtin.a
ifneq ($(filter arm arm64,$(ARCH)),)
include $(if $(CONFIG_CPUFREQ_DT),$(TOPDIR)/kernel/drivers/soc/cpu/cpufreq-dt/Makefile)
endif
include $(if $(CONFIG_QCOM_CPUFREQ_HW),$(TOPDIR)/kernel/drivers/soc/cpu/qcom-cpufreq-hw/Makefile)
obj-y :=
ifneq ($(filter arm arm64,$(ARCH)),)
obj-$(CONFIG_CPUFREQ_DT) += cpufreq-dt/builtin.a
endif
obj-$(CONFIG_QCOM_CPUFREQ_HW) += qcom-cpufreq-hw/builtin.a
target-kernel-drivers-soc-cpu += $(addprefix $(O)/kernel/drivers/soc/cpu/,$(obj-y))
ifneq ($(filter arm arm64,$(ARCH)),)
target-kernel-drivers-soc-cpu += $(O)/kernel/drivers/soc/cpu/psci-cpu.c.o
target-kernel-drivers-soc-cpu += $(O)/kernel/drivers/soc/cpu/spin-table.c.o
target-kernel-drivers-soc-cpu += $(if $(CONFIG_QCOM_SOC),$(O)/kernel/drivers/soc/cpu/qcom-smp.c.o)
endif
$(O)/kernel/drivers/soc/cpu/builtin.a: $(target-kernel-drivers-soc-cpu)
target-kernel-drivers-soc += $(O)/kernel/drivers/soc/cpu/builtin.a
