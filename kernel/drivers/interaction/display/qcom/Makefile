ifeq ($(CONFIG_DISPLAY_MSM),y)
include $(TOPDIR)/kernel/drivers/interaction/display/qcom/qcom-dsi/Makefile
include $(TOPDIR)/kernel/drivers/interaction/display/qcom/dp/Makefile
include $(TOPDIR)/kernel/drivers/interaction/display/qcom/dpu/Makefile
target-kernel-drivers-interaction-display-qcom += $(O)/kernel/drivers/interaction/display/qcom/mdss.c.o
target-kernel-drivers-interaction-display-qcom += $(O)/kernel/drivers/interaction/display/qcom/mdss-perf.c.o
endif
target-kernel-drivers-interaction-display-qcom += $(O)/kernel/drivers/interaction/display/qcom/format.c.o
ifeq ($(CONFIG_DISPLAY_MSM),y)
target-kernel-drivers-interaction-display-qcom += $(target-kernel-drivers-interaction-display-qcom-dp)
target-kernel-drivers-interaction-display-qcom += $(O)/kernel/drivers/interaction/display/qcom/qcom-dsi/builtin.a
target-kernel-drivers-interaction-display-qcom += $(O)/kernel/drivers/interaction/display/qcom/dpu/builtin.a
endif
