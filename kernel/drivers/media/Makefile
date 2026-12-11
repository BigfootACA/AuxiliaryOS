target-kernel-drivers-media += $(if $(CONFIG_VIDEO_QCOM_CAMSS),$(O)/kernel/drivers/media/qcom-camss/resources.c.o)
include $(if $(CONFIG_VIDEO_SNPS_HDMIRX),$(TOPDIR)/kernel/drivers/media/snps-hdmirx/Makefile)
target-kernel-drivers-media += $(if $(CONFIG_VIDEO_SNPS_HDMIRX),$(O)/kernel/drivers/media/snps-hdmirx/builtin.a)
ifeq ($(CONFIG_VIDEO_QCOM_VCODEC),y)
target-kernel-drivers-media += $(O)/kernel/drivers/media/qcom/vcodec/platform.c.o
target-kernel-drivers-media += $(O)/kernel/drivers/media/qcom/vcodec/venus-hfi.c.o
target-kernel-drivers-media += $(O)/kernel/drivers/media/qcom/vcodec/iris-hfi-gen2.c.o
endif
$(O)/kernel/drivers/media/builtin.a: $(target-kernel-drivers-media)
target-kernel-drivers += $(O)/kernel/drivers/media/builtin.a
