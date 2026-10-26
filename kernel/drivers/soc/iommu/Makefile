include $(TOPDIR)/kernel/drivers/soc/iommu/rockchip-iommu/Makefile
include $(TOPDIR)/kernel/drivers/soc/iommu/sun50i/Makefile
include $(TOPDIR)/kernel/drivers/soc/iommu/arm-smmu/Makefile
include $(TOPDIR)/kernel/drivers/soc/iommu/arm-smmu-v3/Makefile
target-kernel-drivers-soc-iommu += $(O)/kernel/drivers/soc/iommu/core.c.o
target-kernel-drivers-soc-iommu += $(O)/kernel/drivers/soc/iommu/mapping.c.o
target-kernel-drivers-soc-iommu += $(O)/kernel/drivers/soc/iommu/arm-smmu-pgtable.c.o
target-kernel-drivers-soc-iommu += $(target-kernel-drivers-soc-iommu-rockchip-iommu)
target-kernel-drivers-soc-iommu += $(target-kernel-drivers-soc-iommu-sun50i)
target-kernel-drivers-soc-iommu += $(target-kernel-drivers-soc-iommu-arm-smmu)
target-kernel-drivers-soc-iommu += $(target-kernel-drivers-soc-iommu-arm-smmu-v3)
target-kernel-drivers-soc-iommu += $(O)/kernel/drivers/soc/iommu/qcom-tbu.c.o
target-kernel-drivers-soc-iommu += $(O)/kernel/drivers/soc/iommu/qcom-qtb500.c.o
target-kernel-drivers-soc-iommu += $(O)/kernel/drivers/soc/iommu/virtio-iommu.c.o
$(O)/kernel/drivers/soc/iommu/builtin.a: $(target-kernel-drivers-soc-iommu)
target-kernel-drivers-soc += $(O)/kernel/drivers/soc/iommu/builtin.a
