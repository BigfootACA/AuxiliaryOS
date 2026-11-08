include $(TOPDIR)/kernel/drivers/storage/mmc/sunxi-mmc/Makefile
include $(TOPDIR)/kernel/drivers/storage/mmc/bcm2711-emmc2/Makefile
include $(TOPDIR)/kernel/drivers/storage/mmc/dw-mmc-rockchip/Makefile
include $(TOPDIR)/kernel/drivers/storage/mmc/dwcmshc/Makefile
include $(TOPDIR)/kernel/drivers/storage/mmc/cqhci/Makefile
include $(if $(CONFIG_QCOM_SOC),$(TOPDIR)/kernel/drivers/storage/mmc/sdhci-msm/Makefile)
target-kernel-drivers-storage-mmc += $(O)/kernel/drivers/storage/mmc/core.c.o
target-kernel-drivers-storage-mmc += $(O)/kernel/drivers/storage/mmc/block-io.c.o
target-kernel-drivers-storage-mmc += $(O)/kernel/drivers/storage/mmc/sd.c.o
target-kernel-drivers-storage-mmc += $(O)/kernel/drivers/storage/mmc/card-block.c.o
target-kernel-drivers-storage-mmc += $(O)/kernel/drivers/storage/mmc/ops.c.o
target-kernel-drivers-storage-mmc += $(O)/kernel/drivers/storage/mmc/mmc.c.o
target-kernel-drivers-storage-mmc += $(O)/kernel/drivers/storage/mmc/spi-sd.c.o
target-kernel-drivers-storage-mmc += $(O)/kernel/drivers/storage/mmc/pwrseq-simple.c.o
target-kernel-drivers-storage-mmc += $(O)/kernel/drivers/storage/mmc/bcm2835-mmc.c.o
target-kernel-drivers-storage-mmc += $(O)/kernel/drivers/storage/mmc/sdhci-pci.c.o
target-kernel-drivers-storage-mmc += $(O)/kernel/drivers/storage/mmc/sunxi-mmc/builtin.a
target-kernel-drivers-storage-mmc += $(O)/kernel/drivers/storage/mmc/bcm2711-emmc2/builtin.a
target-kernel-drivers-storage-mmc += $(O)/kernel/drivers/storage/mmc/dw-mmc-rockchip/builtin.a
target-kernel-drivers-storage-mmc += $(O)/kernel/drivers/storage/mmc/dwcmshc/builtin.a
target-kernel-drivers-storage-mmc += $(O)/kernel/drivers/storage/mmc/cqhci/builtin.a
target-kernel-drivers-storage-mmc += $(O)/kernel/drivers/storage/mmc/sdhci-msm/builtin.a
$(O)/kernel/drivers/storage/mmc/builtin.a: $(target-kernel-drivers-storage-mmc)
target-kernel-drivers-storage += $(O)/kernel/drivers/storage/mmc/builtin.a
