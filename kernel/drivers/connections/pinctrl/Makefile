include $(TOPDIR)/kernel/drivers/connections/pinctrl/core/Makefile
include $(if $(CONFIG_PINCTRL_QCOM),$(TOPDIR)/kernel/drivers/connections/pinctrl/qcom/Makefile)
include $(if $(CONFIG_PINCTRL_SUNXI),$(TOPDIR)/kernel/drivers/connections/pinctrl/sunxi/Makefile)
include $(if $(CONFIG_PINCTRL_ROCKCHIP),$(TOPDIR)/kernel/drivers/connections/pinctrl/rockchip/Makefile)
include $(if $(CONFIG_PINCTRL_BCM),$(TOPDIR)/kernel/drivers/connections/pinctrl/broadcom/Makefile)
target-kernel-drivers-connections-pinctrl += $(O)/kernel/drivers/connections/pinctrl/core/builtin.a
obj-y :=
obj-$(CONFIG_PINCTRL_QCOM) += qcom/builtin.a
obj-$(CONFIG_PINCTRL_SUNXI) += sunxi/builtin.a
obj-$(CONFIG_PINCTRL_ROCKCHIP) += rockchip/builtin.a
obj-$(CONFIG_PINCTRL_BCM) += broadcom/builtin.a
target-kernel-drivers-connections-pinctrl += $(addprefix $(O)/kernel/drivers/connections/pinctrl/,$(obj-y))
$(O)/kernel/drivers/connections/pinctrl/builtin.a: $(target-kernel-drivers-connections-pinctrl)
target-kernel-drivers-connections += $(O)/kernel/drivers/connections/pinctrl/builtin.a
