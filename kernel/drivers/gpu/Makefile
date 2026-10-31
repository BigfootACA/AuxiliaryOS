ifeq ($(CONFIG_DISPLAY_ADRENO),y)
include $(TOPDIR)/kernel/drivers/gpu/adreno/Makefile
include $(TOPDIR)/kernel/drivers/gpu/qcom-gxclkctl/Makefile
target-kernel-drivers-gpu += $(O)/kernel/drivers/gpu/adreno/builtin.a
target-kernel-drivers-gpu += $(O)/kernel/drivers/gpu/qcom-gxclkctl/builtin.a
endif
$(O)/kernel/drivers/gpu/builtin.a: $(target-kernel-drivers-gpu)
target-kernel-drivers += $(O)/kernel/drivers/gpu/builtin.a
