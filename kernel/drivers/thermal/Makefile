include $(TOPDIR)/kernel/drivers/thermal/core/Makefile
include $(if $(CONFIG_THERMAL_ROCKCHIP),$(TOPDIR)/kernel/drivers/thermal/rockchip-thermal/Makefile)
ifeq ($(CONFIG_THERMAL_QCOM),y)
include $(TOPDIR)/kernel/drivers/thermal/qcom-spmi-adc-tm/Makefile
include $(TOPDIR)/kernel/drivers/thermal/qcom-spmi-temp-alarm/Makefile
include $(TOPDIR)/kernel/drivers/thermal/qcom-tsens-v2/Makefile
endif
include $(if $(CONFIG_THERMAL_SUN8I),$(TOPDIR)/kernel/drivers/thermal/sun8i-thermal/Makefile)
ifeq ($(CONFIG_THERMAL_QCOM),y)
target-kernel-drivers-thermal += $(O)/kernel/drivers/thermal/qcom-lmh.c.o
target-kernel-drivers-thermal += $(O)/kernel/drivers/thermal/qcom-spmi-bcl.c.o
target-kernel-drivers-thermal += $(O)/kernel/drivers/thermal/qcom-qmi-sensors.c.o
target-kernel-drivers-thermal += $(O)/kernel/drivers/thermal/qcom-bcl-soc.c.o
endif
$(O)/kernel/drivers/thermal/builtin.a: $(target-kernel-drivers-thermal)
target-kernel-drivers += $(O)/kernel/drivers/thermal/builtin.a
