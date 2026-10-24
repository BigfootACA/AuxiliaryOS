include $(TOPDIR)/kernel/drivers/soc/clock/Makefile
include $(TOPDIR)/kernel/drivers/soc/coresight/Makefile
include $(TOPDIR)/kernel/drivers/soc/cpu/Makefile
include $(TOPDIR)/kernel/drivers/soc/devfreq/Makefile
include $(TOPDIR)/kernel/drivers/soc/dma/Makefile
include $(TOPDIR)/kernel/drivers/soc/edac/Makefile
include $(TOPDIR)/kernel/drivers/soc/firmware/Makefile
include $(TOPDIR)/kernel/drivers/soc/hwspinlock/Makefile
include $(TOPDIR)/kernel/drivers/soc/intc/Makefile
include $(TOPDIR)/kernel/drivers/soc/timer/Makefile
include $(TOPDIR)/kernel/drivers/soc/interconnect/Makefile
include $(TOPDIR)/kernel/drivers/soc/iommu/Makefile
include $(TOPDIR)/kernel/drivers/soc/mailbox/Makefile
include $(TOPDIR)/kernel/drivers/soc/phy/Makefile
include $(TOPDIR)/kernel/drivers/soc/spmi/Makefile
include $(TOPDIR)/kernel/drivers/soc/qcom/Makefile
target-kernel-drivers-soc += $(target-kernel-drivers-soc-qcom)
target-kernel-drivers-soc += $(O)/kernel/drivers/soc/dvfs.c.o
target-kernel-drivers-soc += $(O)/kernel/drivers/soc/rockchip-io-domain.c.o
target-kernel-drivers-soc += $(O)/kernel/drivers/soc/sunxi-sram.c.o
$(O)/kernel/drivers/soc/builtin.a: $(target-kernel-drivers-soc)
target-kernel-drivers += $(O)/kernel/drivers/soc/builtin.a
