include $(TOPDIR)/kernel/video/fonts/Makefile
include $(TOPDIR)/kernel/video/color/Makefile
include $(TOPDIR)/kernel/video/console/Makefile
include $(TOPDIR)/kernel/video/draw/Makefile
include $(TOPDIR)/kernel/video/bootlogo/Makefile
include $(TOPDIR)/kernel/video/window/Makefile
include $(TOPDIR)/kernel/video/logqr/Makefile
target-kernel-video += $(O)/kernel/video/pixel-format.c.o
target-kernel-video += $(target-kernel-video-window)
target-kernel-video += $(target-kernel-video-logqr)
$(O)/kernel/video/builtin.a: $(target-kernel-video)
target-kernel += $(O)/kernel/video/builtin.a
