include $(TOPDIR)/kernel/drivers/soc/dma/sun6i-dma/Makefile
include $(TOPDIR)/kernel/drivers/soc/dma/sun4i-dma/Makefile
include $(TOPDIR)/kernel/drivers/soc/dma/pl330/Makefile
include $(TOPDIR)/kernel/drivers/soc/dma/qcom-bam/Makefile
include $(TOPDIR)/kernel/drivers/soc/dma/qcom-gpi/Makefile
target-kernel-drivers-soc-dma += $(target-kernel-drivers-soc-dma-sun6i-dma)
target-kernel-drivers-soc-dma += $(target-kernel-drivers-soc-dma-sun4i-dma)
target-kernel-drivers-soc-dma += $(target-kernel-drivers-soc-dma-pl330)
target-kernel-drivers-soc-dma += $(target-kernel-drivers-soc-dma-qcom-bam)
target-kernel-drivers-soc-dma += $(target-kernel-drivers-soc-dma-qcom-gpi)
$(O)/kernel/drivers/soc/dma/builtin.a: $(target-kernel-drivers-soc-dma)
target-kernel-drivers-soc += $(O)/kernel/drivers/soc/dma/builtin.a
