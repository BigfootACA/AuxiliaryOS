include $(TOPDIR)/kernel/drivers/interaction/display/core/link/Makefile
include $(TOPDIR)/kernel/drivers/interaction/display/core/fbdev/Makefile
include $(TOPDIR)/kernel/drivers/interaction/display/core/display/Makefile
target-flags-kernel-drivers-interaction-display-core-compositor.c.o += -fno-tree-loop-vectorize
target-kernel-drivers-interaction-display-core += $(target-kernel-drivers-interaction-display-core-display)
target-kernel-drivers-interaction-display-core += $(O)/kernel/drivers/interaction/display/core/compositor.c.o
target-kernel-drivers-interaction-display-core += $(O)/kernel/drivers/interaction/display/core/blit2d.c.o
target-kernel-drivers-interaction-display-core += $(O)/kernel/drivers/interaction/display/core/bridge-chain.c.o
target-kernel-drivers-interaction-display-core += $(O)/kernel/drivers/interaction/display/core/pipeline.c.o
target-kernel-drivers-interaction-display-core += $(O)/kernel/drivers/interaction/display/core/pipeline-routes.c.o
target-kernel-drivers-interaction-display-core += $(target-kernel-drivers-interaction-display-core-link)
target-kernel-drivers-interaction-display-core += $(target-kernel-drivers-interaction-display-core-fbdev)
