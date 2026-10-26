include $(if $(CONFIG_VIDEO_SNPS_HDMIRX),$(TOPDIR)/kernel/drivers/media/snps-hdmirx/Makefile)
target-kernel-drivers-media += $(if $(CONFIG_VIDEO_SNPS_HDMIRX),$(O)/kernel/drivers/media/snps-hdmirx/builtin.a)
$(O)/kernel/drivers/media/builtin.a: $(target-kernel-drivers-media)
target-kernel-drivers += $(O)/kernel/drivers/media/builtin.a
