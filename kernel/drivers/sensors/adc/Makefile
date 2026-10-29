include $(if $(CONFIG_ADC_QCOM),$(TOPDIR)/kernel/drivers/sensors/adc/qcom-spmi-adc/Makefile)
include $(if $(CONFIG_ADC_QCOM),$(TOPDIR)/kernel/drivers/sensors/adc/qcom-spmi-rradc/Makefile)
include $(if $(CONFIG_ADC_QCOM),$(TOPDIR)/kernel/drivers/sensors/adc/qcom-spmi-vadc/Makefile)
target-kernel-drivers-sensors-adc += $(O)/kernel/drivers/sensors/adc/core.c.o
target-kernel-drivers-sensors-adc += $(O)/kernel/drivers/sensors/adc/voltage-divider.c.o
target-kernel-drivers-sensors-adc += $(if $(CONFIG_ADC_ROCKCHIP),$(O)/kernel/drivers/sensors/adc/rockchip-saradc.c.o)
target-kernel-drivers-sensors-adc += $(target-kernel-drivers-sensors-adc-qcom-spmi-adc)
target-kernel-drivers-sensors-adc += $(target-kernel-drivers-sensors-adc-qcom-spmi-rradc)
target-kernel-drivers-sensors-adc += $(target-kernel-drivers-sensors-adc-qcom-spmi-vadc)
target-kernel-drivers-sensors-adc += $(if $(CONFIG_ADC_SUN20I),$(O)/kernel/drivers/sensors/adc/sun20i-gpadc.c.o)
$(O)/kernel/drivers/sensors/adc/builtin.a: $(target-kernel-drivers-sensors-adc)
target-kernel-drivers-sensors += $(O)/kernel/drivers/sensors/adc/builtin.a
