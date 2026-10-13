include $(TOPDIR)/kernel/drivers/sensors/adc/qcom-spmi-adc/Makefile
include $(TOPDIR)/kernel/drivers/sensors/adc/qcom-spmi-rradc/Makefile
target-kernel-drivers-sensors-adc += $(O)/kernel/drivers/sensors/adc/core.c.o
target-kernel-drivers-sensors-adc += $(O)/kernel/drivers/sensors/adc/rockchip-saradc.c.o
target-kernel-drivers-sensors-adc += $(target-kernel-drivers-sensors-adc-qcom-spmi-adc)
target-kernel-drivers-sensors-adc += $(target-kernel-drivers-sensors-adc-qcom-spmi-rradc)
target-kernel-drivers-sensors-adc += $(O)/kernel/drivers/sensors/adc/sun20i-gpadc.c.o
$(O)/kernel/drivers/sensors/adc/builtin.a: $(target-kernel-drivers-sensors-adc)
target-kernel-drivers-sensors += $(O)/kernel/drivers/sensors/adc/builtin.a
