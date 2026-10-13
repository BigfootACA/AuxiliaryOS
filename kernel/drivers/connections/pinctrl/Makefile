include $(TOPDIR)/kernel/drivers/connections/pinctrl/core/Makefile
include $(TOPDIR)/kernel/drivers/connections/pinctrl/qcom/Makefile
include $(TOPDIR)/kernel/drivers/connections/pinctrl/sunxi/Makefile
include $(TOPDIR)/kernel/drivers/connections/pinctrl/rockchip/Makefile
include $(TOPDIR)/kernel/drivers/connections/pinctrl/broadcom/Makefile
target-kernel-drivers-connections-pinctrl += $(O)/kernel/drivers/connections/pinctrl/core/builtin.a
target-kernel-drivers-connections-pinctrl += $(O)/kernel/drivers/connections/pinctrl/qcom/builtin.a
target-kernel-drivers-connections-pinctrl += $(O)/kernel/drivers/connections/pinctrl/sunxi/builtin.a
target-kernel-drivers-connections-pinctrl += $(O)/kernel/drivers/connections/pinctrl/rockchip/builtin.a
target-kernel-drivers-connections-pinctrl += $(O)/kernel/drivers/connections/pinctrl/broadcom/builtin.a
$(O)/kernel/drivers/connections/pinctrl/builtin.a: $(target-kernel-drivers-connections-pinctrl)
target-kernel-drivers-connections += $(O)/kernel/drivers/connections/pinctrl/builtin.a
