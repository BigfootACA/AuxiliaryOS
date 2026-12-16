target-kernel-drivers-media += $(if $(CONFIG_VIDEO_QCOM_CAMSS),$(O)/kernel/drivers/media/qcom-camss/resources.c.o)
include $(if $(CONFIG_VIDEO_SNPS_HDMIRX),$(TOPDIR)/kernel/drivers/media/snps-hdmirx/Makefile)
target-kernel-drivers-media += $(if $(CONFIG_VIDEO_SNPS_HDMIRX),$(O)/kernel/drivers/media/snps-hdmirx/builtin.a)
ifeq ($(CONFIG_VIDEO_QCOM_VCODEC),y)
vcodec-objs := platform.c venus-hfi.c iris-hfi-gen2.c caps.c soc-sdm845.c soc-iris3.c
target-kernel-drivers-media += $(addprefix $(O)/kernel/drivers/media/qcom/vcodec/,$(addsuffix .o,$(vcodec-objs)))
endif
$(O)/kernel/drivers/media/builtin.a: $(target-kernel-drivers-media)
target-kernel-drivers += $(O)/kernel/drivers/media/builtin.a
