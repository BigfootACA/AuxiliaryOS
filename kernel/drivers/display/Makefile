include $(TOPDIR)/kernel/drivers/interaction/display/core/Makefile
include $(TOPDIR)/kernel/drivers/interaction/display/edid/Makefile
include $(TOPDIR)/kernel/drivers/interaction/display/connector/Makefile
target-flags-kernel-drivers-interaction-display-core-compositor.c.o += -fno-tree-loop-vectorize
target-kernel-drivers-display += $(target-kernel-drivers-interaction-display-core)
target-kernel-drivers-display += $(target-kernel-drivers-interaction-display-edid)
target-kernel-drivers-display += $(target-kernel-drivers-interaction-display-connector)
target-kernel-drivers-display += $(O)/kernel/drivers/display/simplefb.c.o
target-kernel-drivers-display += $(O)/kernel/drivers/display/efifb.c.o
target-kernel-drivers-display += $(O)/kernel/drivers/display/qemu-ramfb.c.o
target-kernel-drivers-display += $(O)/kernel/drivers/display/dw-hdmi.c.o
include $(TOPDIR)/kernel/drivers/display/sun4i/Makefile
include $(TOPDIR)/kernel/drivers/display/vc4/Makefile
$(O)/kernel/drivers/display/builtin.a: $(target-kernel-drivers-display)
target-kernel-drivers += $(O)/kernel/drivers/display/builtin.a
