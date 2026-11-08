include $(TOPDIR)/kernel/drivers/soc/clock/Makefile
include $(if $(CONFIG_CORESIGHT),$(TOPDIR)/kernel/drivers/soc/coresight/Makefile)
include $(TOPDIR)/kernel/drivers/soc/cpu/Makefile
include $(TOPDIR)/kernel/drivers/soc/devfreq/Makefile
include $(TOPDIR)/kernel/drivers/soc/dma/Makefile
include $(if $(CONFIG_QCOM_SOC),$(TOPDIR)/kernel/drivers/soc/edac/Makefile)
include $(TOPDIR)/kernel/drivers/soc/firmware/Makefile
include $(TOPDIR)/kernel/drivers/soc/hwspinlock/Makefile
include $(TOPDIR)/kernel/drivers/soc/intc/Makefile
include $(TOPDIR)/kernel/drivers/soc/timer/Makefile
include $(TOPDIR)/kernel/drivers/soc/interconnect/Makefile
include $(TOPDIR)/kernel/drivers/soc/iommu/Makefile
include $(TOPDIR)/kernel/drivers/soc/mailbox/Makefile
include $(TOPDIR)/kernel/drivers/soc/phy/Makefile
include $(TOPDIR)/kernel/drivers/soc/spmi/Makefile
include $(if $(CONFIG_QCOM_SOC),$(TOPDIR)/kernel/drivers/soc/qcom/Makefile)
ifneq ($(filter y,$(CONFIG_QCOM_SOC) $(CONFIG_ATH10K) $(CONFIG_ATH11K) $(CONFIG_ATH12K)),)
include $(TOPDIR)/kernel/drivers/soc/qcom/qmi/Makefile
endif
target-kernel-drivers-soc += $(target-kernel-drivers-soc-qcom)
target-kernel-drivers-soc += $(O)/kernel/drivers/soc/dvfs.c.o
obj-y :=
obj-$(CONFIG_ROCKCHIP_DFI) += rockchip-io-domain.c.o
obj-$(CONFIG_IOMMU_SUN50I) += sunxi-sram.c.o
target-kernel-drivers-soc += $(addprefix $(O)/kernel/drivers/soc/,$(obj-y))
$(O)/kernel/drivers/soc/builtin.a: $(target-kernel-drivers-soc)
target-kernel-drivers += $(O)/kernel/drivers/soc/builtin.a
