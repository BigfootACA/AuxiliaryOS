include $(TOPDIR)/kernel/drivers/interaction/display/core/link/Makefile
include $(TOPDIR)/kernel/drivers/interaction/display/core/fbdev/Makefile
include $(TOPDIR)/kernel/drivers/interaction/display/core/display/Makefile
target-flags-kernel-drivers-interaction-display-core-compositor.c.o += $(no-loop-vectorize)
target-flags-kernel-drivers-interaction-display-core-pixel-ops.c.o += $(no-loop-vectorize)
target-kernel-drivers-interaction-display-core += $(O)/kernel/drivers/interaction/display/core/pixel-ops.c.o
ifeq ($(ARCH),arm64)
target-kernel-drivers-interaction-display-core += $(O)/kernel/drivers/interaction/display/core/pixel-neon.c.o
target-flags-kernel-drivers-interaction-display-core-pixel-neon.c.o += -mno-strict-align -fno-lto
endif
target-kernel-drivers-interaction-display-core += $(target-kernel-drivers-interaction-display-core-display)
target-kernel-drivers-interaction-display-core += $(O)/kernel/drivers/interaction/display/core/compositor.c.o
target-kernel-drivers-interaction-display-core += $(O)/kernel/drivers/interaction/display/core/blit2d.c.o
target-kernel-drivers-interaction-display-core += $(O)/kernel/drivers/interaction/display/core/gfx2d-bo.c.o
target-kernel-drivers-interaction-display-core += $(O)/kernel/drivers/interaction/display/core/gfx2d-color.c.o
target-kernel-drivers-interaction-display-core += $(O)/kernel/drivers/interaction/display/core/gfx2d-mapping.c.o
target-kernel-drivers-interaction-display-core += $(O)/kernel/drivers/interaction/display/core/gfx2d-cpu.c.o
target-kernel-drivers-interaction-display-core += $(O)/kernel/drivers/interaction/display/core/gfx2d-paint.c.o
target-kernel-drivers-interaction-display-core += $(O)/kernel/drivers/interaction/display/core/gfx2d-queue.c.o
target-kernel-drivers-interaction-display-core += $(O)/kernel/drivers/interaction/display/core/bridge-chain.c.o
target-kernel-drivers-interaction-display-core += $(O)/kernel/drivers/interaction/display/core/pipeline.c.o
target-kernel-drivers-interaction-display-core += $(O)/kernel/drivers/interaction/display/core/pipeline-routes.c.o
target-kernel-drivers-interaction-display-core += $(target-kernel-drivers-interaction-display-core-link)
target-kernel-drivers-interaction-display-core += $(target-kernel-drivers-interaction-display-core-fbdev)
