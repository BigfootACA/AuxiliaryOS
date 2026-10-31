include $(TOPDIR)/kernel/drivers/interaction/display/core/Makefile
include $(TOPDIR)/kernel/drivers/interaction/display/edid/Makefile
include $(TOPDIR)/kernel/drivers/interaction/display/connector/Makefile
include $(if $(CONFIG_DISPLAY_BRIDGE_HARDWARE),$(TOPDIR)/kernel/drivers/interaction/display/bridge/Makefile)
include $(if $(CONFIG_DISPLAY_PANEL_HARDWARE),$(TOPDIR)/kernel/drivers/interaction/display/panel/Makefile)
include $(TOPDIR)/kernel/drivers/interaction/display/simple/Makefile
include $(TOPDIR)/kernel/drivers/interaction/display/backlight/Makefile
include $(TOPDIR)/kernel/drivers/interaction/display/qcom/Makefile
include $(if $(CONFIG_DISPLAY_ROCKCHIP),$(TOPDIR)/kernel/drivers/interaction/display/rockchip/Makefile)
include $(if $(CONFIG_DISPLAY_SUN4I),$(TOPDIR)/kernel/drivers/interaction/display/sun4i/Makefile)
include $(if $(CONFIG_DISPLAY_VC4),$(TOPDIR)/kernel/drivers/interaction/display/vc4/Makefile)
include $(TOPDIR)/kernel/drivers/interaction/display/blit2d/Makefile
target-kernel-drivers-interaction-display += $(target-kernel-drivers-interaction-display-core)
target-kernel-drivers-interaction-display += $(target-kernel-drivers-interaction-display-edid)
target-kernel-drivers-interaction-display += $(target-kernel-drivers-interaction-display-connector)
target-kernel-drivers-interaction-display += $(target-kernel-drivers-interaction-display-bridge)
target-kernel-drivers-interaction-display += $(target-kernel-drivers-interaction-display-panel)
target-kernel-drivers-interaction-display += $(target-kernel-drivers-interaction-display-simple)
target-kernel-drivers-interaction-display += $(target-kernel-drivers-interaction-display-backlight)
target-kernel-drivers-interaction-display += $(target-kernel-drivers-interaction-display-qcom)
target-kernel-drivers-interaction-display += $(target-kernel-drivers-interaction-display-rockchip)
target-kernel-drivers-interaction-display += $(target-kernel-drivers-interaction-display-sun4i)
target-kernel-drivers-interaction-display += $(target-kernel-drivers-interaction-display-vc4)
target-kernel-drivers-interaction-display += $(O)/kernel/drivers/interaction/display/blit2d/builtin.a
obj-y :=
obj-$(CONFIG_DISPLAY_VIRTIO_GPU) += virtio-gpu.c.o virtio-gpu-lifecycle.c.o
target-kernel-drivers-interaction-display += $(addprefix $(O)/kernel/drivers/interaction/display/,$(obj-y))
$(O)/kernel/drivers/interaction/display/builtin.a: $(target-kernel-drivers-interaction-display)
target-kernel-drivers-interaction += $(O)/kernel/drivers/interaction/display/builtin.a
