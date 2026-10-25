legacy-qcom-drivers := \
	adc adsp bam bluetooth fan fastrpc fingerprint fs19xx gpi graphics i2c \
	ktz8866 lid nanosic novatek panels panel-xml pcie qce rng sc96231 \
	sdhc spi tsens uart ufs usb
target-kernel-drivers-base-acpi-dt-qcom += $(addprefix $(O)/kernel/drivers/base/acpi/dt/qcom/,$(addsuffix .c.o,$(legacy-qcom-drivers)))
