include $(if $(CONFIG_IOMMU_ROCKCHIP),$(TOPDIR)/kernel/drivers/soc/iommu/rockchip-iommu/Makefile)
include $(if $(CONFIG_IOMMU_SUN50I),$(TOPDIR)/kernel/drivers/soc/iommu/sun50i/Makefile)
ifneq ($(filter arm arm64,$(ARCH)),)
include $(if $(CONFIG_ARM_SMMU),$(TOPDIR)/kernel/drivers/soc/iommu/arm-smmu/Makefile)
include $(if $(CONFIG_ARM_SMMU_V3),$(TOPDIR)/kernel/drivers/soc/iommu/arm-smmu-v3/Makefile)
include $(if $(CONFIG_QCOM_IOMMU),$(TOPDIR)/kernel/drivers/soc/iommu/qcom-iommu/Makefile)
endif
target-kernel-drivers-soc-iommu += $(O)/kernel/drivers/soc/iommu/core.c.o
target-kernel-drivers-soc-iommu += $(O)/kernel/drivers/soc/iommu/mapping.c.o
target-kernel-drivers-soc-iommu += $(O)/kernel/drivers/soc/iommu/ownership.c.o
target-kernel-drivers-soc-iommu += $(O)/kernel/drivers/soc/iommu/arm-smmu-pgtable.c.o
target-kernel-drivers-soc-iommu += $(target-kernel-drivers-soc-iommu-rockchip-iommu)
target-kernel-drivers-soc-iommu += $(target-kernel-drivers-soc-iommu-sun50i)
target-kernel-drivers-soc-iommu += $(target-kernel-drivers-soc-iommu-arm-smmu)
target-kernel-drivers-soc-iommu += $(target-kernel-drivers-soc-iommu-arm-smmu-v3)
target-kernel-drivers-soc-iommu += $(target-kernel-drivers-soc-iommu-qcom-iommu)
obj-y :=
obj-$(CONFIG_ARM_SMMU) += qcom-tbu.c.o
obj-$(CONFIG_ARM_SMMU) += qcom-qtb500.c.o
obj-$(CONFIG_VIRTIO_IOMMU) += virtio-iommu.c.o
target-kernel-drivers-soc-iommu += $(addprefix $(O)/kernel/drivers/soc/iommu/,$(obj-y))
$(O)/kernel/drivers/soc/iommu/builtin.a: $(target-kernel-drivers-soc-iommu)
target-kernel-drivers-soc += $(O)/kernel/drivers/soc/iommu/builtin.a
