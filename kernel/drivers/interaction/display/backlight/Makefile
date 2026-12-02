include $(if $(CONFIG_BACKLIGHT_QCOM_WLED),$(TOPDIR)/kernel/drivers/interaction/display/backlight/qcom-wled/Makefile)
target-kernel-drivers-interaction-display-backlight += $(O)/kernel/drivers/interaction/display/backlight/core.c.o
target-kernel-drivers-interaction-display-backlight += $(O)/kernel/drivers/interaction/display/backlight/ipcbus.c.o
obj-y :=
obj-$(CONFIG_BACKLIGHT_KTZ8866) += ktz8866.c.o
obj-$(CONFIG_BACKLIGHT_AW99706) += aw99706.c.o
obj-$(CONFIG_BACKLIGHT_QCOM_WLED) += qcom-wled/builtin.a
target-kernel-drivers-interaction-display-backlight := $(target-kernel-drivers-interaction-display-backlight) $(addprefix $(O)/kernel/drivers/interaction/display/backlight/,$(obj-y))
