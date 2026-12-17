target-kernel-drivers-media += $(if $(CONFIG_VIDEO_QCOM_CAMSS),$(O)/kernel/drivers/media/qcom-camss/resources.c.o)
include $(if $(CONFIG_VIDEO_SNPS_HDMIRX),$(TOPDIR)/kernel/drivers/media/snps-hdmirx/Makefile)
target-kernel-drivers-media += $(if $(CONFIG_VIDEO_SNPS_HDMIRX),$(O)/kernel/drivers/media/snps-hdmirx/builtin.a)
ifeq ($(CONFIG_VIDEO_QCOM_VCODEC),y)
vcodec-objs := platform.c hfi-gen1.c hfi-gen2.c hfi-queue.c hfi.c bufsize-gen1.c bufsize-gen2.c bufsize-gen2-enc.c caps.c soc-sdm845.c soc-iris3.c buffers.c inst.c core.c
vcodec-objs += resources.c firmware.c power.c vpu-common.c vpu-iris3.c vpu-venus4.c hfi-memory.c
vcodec-objs += $(if $(CONFIG_FULL_SELFTEST),fakefw.c)
target-kernel-drivers-media += $(addprefix $(O)/kernel/drivers/media/qcom/vcodec/,$(addsuffix .o,$(vcodec-objs)))
endif
$(O)/kernel/drivers/media/builtin.a: $(target-kernel-drivers-media)
target-kernel-drivers += $(O)/kernel/drivers/media/builtin.a
