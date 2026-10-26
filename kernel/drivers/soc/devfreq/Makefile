include $(if $(CONFIG_QCOM_ICC_BWMON),$(TOPDIR)/kernel/drivers/soc/devfreq/qcom-icc-bwmon/Makefile)
target-kernel-drivers-soc-devfreq += $(O)/kernel/drivers/soc/devfreq/event.c.o
target-kernel-drivers-soc-devfreq += $(O)/kernel/drivers/soc/devfreq/core.c.o
obj-y :=
obj-$(CONFIG_ROCKCHIP_DFI) += rockchip-dfi.c.o
target-kernel-drivers-soc-devfreq += $(addprefix $(O)/kernel/drivers/soc/devfreq/,$(obj-y))
$(O)/kernel/drivers/soc/devfreq/builtin.a: $(target-kernel-drivers-soc-devfreq)
target-kernel-drivers-soc += $(O)/kernel/drivers/soc/devfreq/builtin.a
