include $(TOPDIR)/kernel/drivers/thermal/core/Makefile
include $(TOPDIR)/kernel/drivers/thermal/rockchip-thermal/Makefile
include $(TOPDIR)/kernel/drivers/thermal/qcom-spmi-adc-tm/Makefile
include $(TOPDIR)/kernel/drivers/thermal/qcom-spmi-temp-alarm/Makefile
include $(TOPDIR)/kernel/drivers/thermal/qcom-tsens-v2/Makefile
include $(TOPDIR)/kernel/drivers/thermal/sun8i-thermal/Makefile
target-kernel-drivers-thermal += $(O)/kernel/drivers/thermal/qcom-lmh.c.o
target-kernel-drivers-thermal += $(O)/kernel/drivers/thermal/qcom-spmi-bcl.c.o
$(O)/kernel/drivers/thermal/builtin.a: $(target-kernel-drivers-thermal)
target-kernel-drivers += $(O)/kernel/drivers/thermal/builtin.a
