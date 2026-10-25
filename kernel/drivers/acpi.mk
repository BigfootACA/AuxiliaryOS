# Driver ACPI parts are shared by the kernel and the DTB host tool.
driver-acpi-sources := \
	kernel/drivers/soc/qcom/acpi-downstream.c \
	kernel/drivers/connections/pinctrl/qcom/qcom-msm/acpi-gpio.c \
	kernel/drivers/connections/pinctrl/qcom/qcom-msm/acpi.c \
	kernel/drivers/connections/pinctrl/qcom/qcom-sm8750-data/acpi.c \
	kernel/drivers/soc/clock/qcom/qcom-gcc/acpi.c \
	kernel/drivers/soc/clock/qcom/qcom-gcc/acpi-sm8750.c \
	kernel/drivers/soc/iommu/arm-smmu/acpi-sm8750.c \
	kernel/drivers/soc/iommu/arm-smmu/acpi.c \
	kernel/drivers/soc/mailbox/qcom-ipcc-acpi.c \
	kernel/drivers/soc/mailbox/qcom-cpucp-acpi.c \
	kernel/drivers/soc/firmware/qcom-scm/acpi.c \
	kernel/drivers/soc/firmware/scmi-smc/acpi.c \
	kernel/drivers/soc/qcom/llcc/acpi.c \
	kernel/drivers/soc/qcom/smem/acpi.c \
	kernel/drivers/soc/qcom/smem/acpi-globals.c \
	kernel/drivers/soc/qcom/smem/acpi-services.c \
	kernel/drivers/soc/qcom/pmic-glink-acpi.c \
	kernel/drivers/power/pmdomain/qcom-rpmhpd-acpi.c \
	kernel/drivers/power/regulator/fixed-regulator-acpi.c \
	kernel/drivers/power/regulator/qcom/qcom-rpmh-regulator/acpi.c \
	kernel/drivers/soc/spmi/qcom-spmi-pmic-arb/acpi.c \
	kernel/drivers/soc/firmware/psci/acpi.c \
	kernel/drivers/soc/timer/arm-arch-timer-acpi.c \

ifeq ($(ACPI_DT_HOST),1)
driver-acpi-sources += $(wildcard kernel/drivers/base/acpi/dt/qcom/*.c)
driver-acpi-sources += \
	kernel/arch/arm64/cpu/timer.c \
	kernel/drivers/connections/pinctrl/qcom/qcom-msm/driver.c \
	kernel/drivers/power/regulator/fixed-regulator.c \
	kernel/drivers/soc/firmware/psci/psci-firmware.c \
	kernel/drivers/soc/firmware/qcom-scm/registration.c \
	kernel/drivers/soc/firmware/scmi-smc/driver.c \
	kernel/drivers/soc/iommu/arm-smmu/platform.c \
	kernel/drivers/soc/mailbox/qcom-cpucp.c \
	kernel/drivers/soc/mailbox/qcom-ipcc.c \
	kernel/drivers/soc/qcom/llcc/registration.c \
	kernel/drivers/soc/qcom/pmic-glink.c \
	kernel/drivers/soc/qcom/smem/api.c \
	kernel/drivers/soc/spmi/qcom-spmi-pmic-arb/registration.c
.PHONY: acpi-sources
acpi-sources:
	@printf '%s\n' $(driver-acpi-sources)
else
target-kernel-drivers += $(addprefix $(O)/,$(addsuffix .o,$(driver-acpi-sources)))
$(foreach src,$(driver-acpi-sources),$(eval target-flags-$(subst /,-,$(src)).o += -Wno-unused-parameter))
endif
