# SPDX-License-Identifier: LGPL-3.0-or-later
# Driver ACPI parts are shared by the kernel and the DTB host tool.
driver-acpi-sources := \
	kernel/drivers/soc/qcom/acpi-downstream.c \
	kernel/drivers/sensors/adc/qcom-spmi-adc/acpi.c \
	kernel/drivers/remoteproc/qcom-q6v5-pas/acpi.c \
	kernel/drivers/soc/dma/qcom-bam/acpi.c \
	kernel/drivers/radio/bluetooth/qcom-wcn-acpi.c \
	kernel/drivers/soc/clock/qcom/qcom-gcc/acpi.c \
	kernel/drivers/soc/clock/qcom/qcom-gcc/acpi-sm8750.c \
	kernel/drivers/soc/clock/qcom/qcom-gcc/acpi-eliza.c \
	kernel/drivers/soc/iommu/arm-smmu/acpi-sm8750.c \
	kernel/drivers/sensors/hwmon/pwm-fan-acpi.c \
	kernel/drivers/remoteproc/fastrpc.c \
	kernel/drivers/interaction/input/fingerprint/goodix-gf3656.c \
	kernel/drivers/sound/codecs/fs19xx.c \
	kernel/drivers/sound/codecs/aw882xx.c \
	kernel/drivers/interaction/input/aw8693x-acpi.c \
	kernel/drivers/media/qcom-camss/acpi.c \
	kernel/drivers/soc/dma/qcom-gpi/acpi.c \
	kernel/drivers/connections/pinctrl/qcom/qcom-msm/acpi-gpio.c \
	kernel/drivers/interaction/display/qcom/acpi.c \
	kernel/drivers/connections/i2c/qcom-geni-i2c/acpi.c \
	kernel/drivers/soc/mailbox/qcom-ipcc-acpi.c \
	kernel/drivers/soc/mailbox/qcom-cpucp-acpi.c \
	kernel/drivers/interaction/display/backlight/ktz8866-acpi.c \
	kernel/drivers/interaction/display/backlight/aw99706-acpi.c \
	kernel/drivers/interaction/input/button/gpio-keys-acpi.c \
	kernel/drivers/soc/qcom/llcc/acpi.c \
	kernel/drivers/soc/qcom/smem/acpi.c \
	kernel/drivers/soc/qcom/smem/acpi-globals.c \
	kernel/drivers/soc/qcom/smem/acpi-services.c \
	kernel/drivers/interaction/input/keyboard/nanosic-keyboard/acpi.c \
	kernel/drivers/interaction/input/mcu-gamepad-acpi.c \
	kernel/drivers/interaction/input/touchscreen/focaltech-acpi.c \
	kernel/drivers/interaction/input/touchscreen/goodix-berlin-acpi.c \
	kernel/drivers/interaction/input/touchscreen/novatek-nt36532/acpi.c \
	kernel/drivers/interaction/display/qcom/panels.c \
	kernel/drivers/interaction/display/qcom/panel-dsc.c \
	kernel/drivers/interaction/display/qcom/panel-xml.c \
	kernel/drivers/pci/qcom-dw/acpi.c \
	kernel/drivers/pci/ecam-acpi.c \
	kernel/drivers/power/pmdomain/qcom-rpmhpd-acpi.c \
	kernel/drivers/connections/pinctrl/qcom/qcom-msm/acpi.c \
	kernel/drivers/connections/pinctrl/qcom/qcom-sm8750-data/acpi.c \
	kernel/drivers/connections/pinctrl/qcom/qcom-eliza-acpi.c \
	kernel/drivers/soc/qcom/pmic-glink-acpi.c \
	kernel/drivers/crypt/crypto/qcom-qce/acpi.c \
	kernel/drivers/power/regulator/fixed-regulator-acpi.c \
	kernel/drivers/power/regulator/qcom/qcom-rpmh-regulator/acpi.c \
	kernel/drivers/crypt/rng/qcom-rng-acpi.c \
	kernel/drivers/power/supply/sc96231-acpi.c \
	kernel/drivers/soc/firmware/qcom-scm/acpi.c \
	kernel/drivers/soc/firmware/scmi-smc/acpi.c \
	kernel/drivers/storage/mmc/sdhci-msm/acpi.c \
	kernel/drivers/soc/iommu/arm-smmu/acpi.c \
	kernel/drivers/connections/spi/qcom-geni-spi/acpi.c \
	kernel/drivers/soc/spmi/qcom-spmi-pmic-arb/acpi.c \
	kernel/drivers/thermal/qcom-tsens-v2/acpi.c \
	kernel/drivers/serial/msm-geni-acpi.c \
	kernel/drivers/storage/ufs/ufs-qcom/acpi.c \
	kernel/drivers/usb/dwc3/acpi.c \
	kernel/drivers/soc/timer/arm-arch-timer-acpi.c \
	kernel/drivers/soc/firmware/psci/acpi.c

ifeq ($(ACPI_DT_HOST),1)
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
	kernel/drivers/interaction/input/touchscreen/goodix-berlin.c \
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
driver-acpi-y := kernel/drivers/soc/qcom/acpi-downstream.c
driver-acpi-$(CONFIG_ADC_QCOM) += kernel/drivers/sensors/adc/qcom-spmi-adc/acpi.c
driver-acpi-$(CONFIG_QCOM_SOC) += kernel/drivers/remoteproc/qcom-q6v5-pas/acpi.c
driver-acpi-$(CONFIG_DMA_QCOM) += kernel/drivers/soc/dma/qcom-bam/acpi.c
driver-acpi-$(CONFIG_QCOM_SOC) += kernel/drivers/radio/bluetooth/qcom-wcn-acpi.c
driver-acpi-$(CONFIG_COMMON_CLK_QCOM) += \
	kernel/drivers/soc/clock/qcom/qcom-gcc/acpi.c \
	kernel/drivers/soc/clock/qcom/qcom-gcc/acpi-sm8750.c \
	kernel/drivers/soc/clock/qcom/qcom-gcc/acpi-eliza.c
driver-acpi-$(CONFIG_ARM_SMMU) += kernel/drivers/soc/iommu/arm-smmu/acpi-sm8750.c
driver-acpi-$(CONFIG_HWMON_PWM_FAN) += kernel/drivers/sensors/hwmon/pwm-fan-acpi.c
driver-acpi-$(CONFIG_QCOM_SOC) += kernel/drivers/remoteproc/fastrpc.c
driver-acpi-$(CONFIG_QCOM_SOC) += kernel/drivers/interaction/input/fingerprint/goodix-gf3656.c
driver-acpi-$(CONFIG_QCOM_SOC) += kernel/drivers/sound/codecs/fs19xx.c
driver-acpi-$(CONFIG_QCOM_SOC) += kernel/drivers/sound/codecs/aw882xx.c
driver-acpi-$(CONFIG_QCOM_SOC) += kernel/drivers/interaction/input/aw8693x-acpi.c
driver-acpi-$(CONFIG_VIDEO_QCOM_CAMSS) += kernel/drivers/media/qcom-camss/acpi.c
driver-acpi-$(CONFIG_DMA_QCOM) += kernel/drivers/soc/dma/qcom-gpi/acpi.c
driver-acpi-$(CONFIG_PINCTRL_QCOM) += kernel/drivers/connections/pinctrl/qcom/qcom-msm/acpi-gpio.c
driver-acpi-$(CONFIG_DISPLAY_MSM) += kernel/drivers/interaction/display/qcom/acpi.c
driver-acpi-$(CONFIG_I2C_QCOM_GENI) += kernel/drivers/connections/i2c/qcom-geni-i2c/acpi.c
driver-acpi-$(CONFIG_MAILBOX_QCOM) += kernel/drivers/soc/mailbox/qcom-ipcc-acpi.c
driver-acpi-$(CONFIG_MAILBOX_QCOM) += kernel/drivers/soc/mailbox/qcom-cpucp-acpi.c
driver-acpi-$(CONFIG_BACKLIGHT_KTZ8866) += kernel/drivers/interaction/display/backlight/ktz8866-acpi.c
driver-acpi-$(CONFIG_QCOM_SOC) += kernel/drivers/interaction/display/backlight/aw99706-acpi.c
driver-acpi-$(CONFIG_INPUT_BUTTONS) += kernel/drivers/interaction/input/button/gpio-keys-acpi.c
driver-acpi-$(CONFIG_QCOM_SOC) += kernel/drivers/soc/qcom/llcc/acpi.c
driver-acpi-$(CONFIG_QCOM_SOC) += kernel/drivers/soc/qcom/smem/acpi.c
driver-acpi-$(CONFIG_QCOM_SOC) += kernel/drivers/soc/qcom/smem/acpi-globals.c
driver-acpi-$(CONFIG_QCOM_SOC) += kernel/drivers/soc/qcom/smem/acpi-services.c
driver-acpi-$(CONFIG_KEYBOARD_NANOSIC) += kernel/drivers/interaction/input/keyboard/nanosic-keyboard/acpi.c
driver-acpi-y += kernel/drivers/interaction/input/mcu-gamepad-acpi.c
driver-acpi-$(CONFIG_TOUCHSCREEN_I2C) += kernel/drivers/interaction/input/touchscreen/focaltech-acpi.c
driver-acpi-$(CONFIG_TOUCHSCREEN_I2C) += kernel/drivers/interaction/input/touchscreen/goodix-berlin-acpi.c
driver-acpi-$(CONFIG_DISPLAY_PANEL_NOVATEK_NT36532) += kernel/drivers/interaction/input/touchscreen/novatek-nt36532/acpi.c
driver-acpi-$(CONFIG_DISPLAY_MSM) += kernel/drivers/interaction/display/qcom/panels.c
driver-acpi-$(CONFIG_DISPLAY_MSM) += kernel/drivers/interaction/display/qcom/panel-xml.c
driver-acpi-$(CONFIG_PCI_QCOM) += kernel/drivers/pci/qcom-dw/acpi.c
driver-acpi-y += kernel/drivers/pci/ecam-acpi.c
driver-acpi-$(CONFIG_QCOM_RPMHPD) += kernel/drivers/power/pmdomain/qcom-rpmhpd-acpi.c
driver-acpi-$(CONFIG_PINCTRL_QCOM) += kernel/drivers/connections/pinctrl/qcom/qcom-msm/acpi.c
driver-acpi-$(CONFIG_PINCTRL_QCOM) += kernel/drivers/connections/pinctrl/qcom/qcom-sm8750-data/acpi.c
driver-acpi-$(CONFIG_PINCTRL_QCOM) += kernel/drivers/connections/pinctrl/qcom/qcom-eliza-acpi.c
driver-acpi-$(CONFIG_QCOM_SOC) += kernel/drivers/soc/qcom/pmic-glink-acpi.c
driver-acpi-$(CONFIG_CRYPTO_QCOM_QCE) += kernel/drivers/crypt/crypto/qcom-qce/acpi.c
driver-acpi-y += kernel/drivers/power/regulator/fixed-regulator-acpi.c
driver-acpi-$(CONFIG_QCOM_SOC) += kernel/drivers/power/regulator/qcom/qcom-rpmh-regulator/acpi.c
driver-acpi-$(CONFIG_RNG_QCOM) += kernel/drivers/crypt/rng/qcom-rng-acpi.c
driver-acpi-$(CONFIG_CHARGER_SC96231) += kernel/drivers/power/supply/sc96231-acpi.c
driver-acpi-$(CONFIG_QCOM_SOC) += kernel/drivers/soc/firmware/qcom-scm/acpi.c
driver-acpi-$(CONFIG_ARM_SCMI) += kernel/drivers/soc/firmware/scmi-smc/acpi.c
driver-acpi-$(CONFIG_MMC) += kernel/drivers/storage/mmc/sdhci-msm/acpi.c
driver-acpi-$(CONFIG_ARM_SMMU) += kernel/drivers/soc/iommu/arm-smmu/acpi.c
driver-acpi-$(CONFIG_SPI_QCOM_GENI) += kernel/drivers/connections/spi/qcom-geni-spi/acpi.c
driver-acpi-$(CONFIG_SPMI_QCOM) += kernel/drivers/soc/spmi/qcom-spmi-pmic-arb/acpi.c
driver-acpi-$(CONFIG_THERMAL_QCOM) += kernel/drivers/thermal/qcom-tsens-v2/acpi.c
driver-acpi-$(CONFIG_SERIAL_QCOM) += kernel/drivers/serial/msm-geni-acpi.c
driver-acpi-$(CONFIG_UFS) += kernel/drivers/storage/ufs/ufs-qcom/acpi.c
driver-acpi-$(CONFIG_USB_DWC3) += kernel/drivers/usb/dwc3/acpi.c
ifneq ($(filter arm arm64,$(ARCH)),)
driver-acpi-y += kernel/drivers/soc/timer/arm-arch-timer-acpi.c
driver-acpi-y += kernel/drivers/soc/firmware/psci/acpi.c
endif
driver-acpi-sources := $(driver-acpi-y)
target-kernel-drivers += $(addprefix $(O)/,$(addsuffix .o,$(driver-acpi-sources)))
$(foreach src,$(driver-acpi-sources),$(eval target-flags-$(subst /,-,$(src)).o += -Wno-unused-parameter))
endif
