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
	kernel/drivers/sensors/adc/qcom-spmi-adc/acpi.c \
	kernel/drivers/soc/dma/qcom-bam/acpi.c \
	kernel/drivers/soc/dma/qcom-gpi/acpi.c \
	kernel/drivers/connections/i2c/qcom-geni-i2c/acpi.c \
	kernel/drivers/connections/spi/qcom-geni-spi/acpi.c \
	kernel/drivers/crypt/crypto/qcom-qce/acpi.c \
	kernel/drivers/crypt/rng/qcom-rng-acpi.c \
	kernel/drivers/pci/ecam-acpi.c \
	kernel/drivers/pci/qcom-dw/acpi.c \
	kernel/drivers/sensors/hwmon/pwm-fan-acpi.c \
	kernel/drivers/serial/msm-geni-acpi.c \
	kernel/drivers/storage/mmc/sdhci-msm/acpi.c \
	kernel/drivers/storage/ufs/ufs-qcom/acpi.c \
	kernel/drivers/thermal/qcom-tsens-v2/acpi.c \
	kernel/drivers/usb/dwc3/acpi.c \
	kernel/drivers/interaction/display/backlight/ktz8866-acpi.c \
	kernel/drivers/interaction/display/qcom/acpi.c \
	kernel/drivers/interaction/display/qcom/panels.c \
	kernel/drivers/interaction/display/qcom/panel-xml.c \
	kernel/drivers/interaction/input/button/gpio-keys-acpi.c \
	kernel/drivers/interaction/input/fingerprint/goodix-gf3656.c \
	kernel/drivers/interaction/input/keyboard/nanosic-keyboard/acpi.c \
	kernel/drivers/interaction/input/touchscreen/novatek-nt36532/acpi.c \
	kernel/drivers/power/supply/sc96231-acpi.c \
	kernel/drivers/radio/bluetooth/qcom-wcn-acpi.c \
	kernel/drivers/remoteproc/fastrpc.c \
	kernel/drivers/remoteproc/qcom-q6v5-pas/acpi.c \
	kernel/drivers/sound/codecs/fs19xx.c

ifeq ($(ACPI_DT_HOST),1)
driver-acpi-sources += $(wildcard kernel/drivers/base/acpi/dt/qcom/*.c)
driver-acpi-sources += \
	kernel/arch/arm64/cpu/timer.c \
	kernel/drivers/connections/i2c/qcom-geni-i2c/controller.c \
	kernel/drivers/connections/pinctrl/qcom/qcom-msm/driver.c \
	kernel/drivers/connections/spi/qcom-geni-spi/driver.c \
	kernel/drivers/crypt/crypto/qcom-qce/provider.c \
	kernel/drivers/crypt/rng/qcom-rng.c \
	kernel/drivers/interaction/display/backlight/ktz8866.c \
	kernel/drivers/interaction/display/qcom/mdss.c \
	kernel/drivers/interaction/input/button/gpio-keys.c \
	kernel/drivers/interaction/input/button/remote-switch.c \
	kernel/drivers/interaction/input/keyboard/nanosic-keyboard/lifecycle.c \
	kernel/drivers/interaction/input/touchscreen/novatek-nt36532/lifecycle.c \
	kernel/drivers/pci/ecam.c \
	kernel/drivers/pci/qcom-dw/lifecycle.c \
	kernel/drivers/power/regulator/fixed-regulator.c \
	kernel/drivers/power/supply/sc96231.c \
	kernel/drivers/remoteproc/qcom-q6v5-pas/matches.c \
	kernel/drivers/sensors/adc/qcom-spmi-adc/driver.c \
	kernel/drivers/sensors/hwmon/pwm-fan.c \
	kernel/drivers/serial/msm_geni.c \
	kernel/drivers/soc/dma/qcom-bam/registration.c \
	kernel/drivers/soc/dma/qcom-gpi/controller.c \
	kernel/drivers/soc/firmware/psci/psci-firmware.c \
	kernel/drivers/soc/firmware/qcom-scm/registration.c \
	kernel/drivers/soc/firmware/scmi-smc/driver.c \
	kernel/drivers/soc/iommu/arm-smmu/platform.c \
	kernel/drivers/soc/mailbox/qcom-cpucp.c \
	kernel/drivers/soc/mailbox/qcom-ipcc.c \
	kernel/drivers/soc/qcom/llcc/registration.c \
	kernel/drivers/soc/qcom/pmic-glink.c \
	kernel/drivers/soc/qcom/smem/api.c \
	kernel/drivers/soc/spmi/qcom-spmi-pmic-arb/registration.c \
	kernel/drivers/storage/mmc/sdhci-msm/registration.c \
	kernel/drivers/storage/ufs/ufs-qcom/driver.c \
	kernel/drivers/thermal/qcom-tsens-v2/registration.c \
	kernel/drivers/usb/dwc3/dwc3-host/driver.c \
	kernel/drivers/usb/dwc3/dwc3-qcom.c
.PHONY: acpi-sources
acpi-sources:
	@printf '%s\n' $(driver-acpi-sources)
else
target-kernel-drivers += $(addprefix $(O)/,$(addsuffix .o,$(driver-acpi-sources)))
$(foreach src,$(driver-acpi-sources),$(eval target-flags-$(subst /,-,$(src)).o += -Wno-unused-parameter))
endif
