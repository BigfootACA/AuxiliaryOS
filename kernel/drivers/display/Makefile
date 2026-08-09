target-kernel-drivers-display += $(O)/kernel/drivers/display/display.c.o
target-kernel-drivers-display += $(O)/kernel/drivers/display/compositor.c.o
target-kernel-drivers-display += $(O)/kernel/drivers/display/fbdev.c.o
target-kernel-drivers-display += $(O)/kernel/drivers/display/simplefb.c.o
target-kernel-drivers-display += $(O)/kernel/drivers/display/efifb.c.o
target-kernel-drivers-display += $(O)/kernel/drivers/display/qemu-ramfb.c.o
include $(TOPDIR)/kernel/drivers/display/drm/Makefile
target-kernel-drivers-display += $(O)/kernel/drivers/display/pipeline.c.o
target-kernel-drivers-display += $(O)/kernel/drivers/display/output.c.o
target-kernel-drivers-display += $(O)/kernel/drivers/display/link.c.o
target-kernel-drivers-display += $(O)/kernel/drivers/display/pipeline-selftest.c.o
target-kernel-drivers-display += $(O)/kernel/drivers/display/dw-hdmi.c.o
include $(TOPDIR)/kernel/drivers/display/sun4i/Makefile
include $(TOPDIR)/kernel/drivers/display/vc4/Makefile
$(O)/kernel/drivers/display/builtin.a: $(target-kernel-drivers-display)
target-kernel-drivers += $(O)/kernel/drivers/display/builtin.a
