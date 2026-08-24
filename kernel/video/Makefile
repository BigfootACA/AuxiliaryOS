include $(TOPDIR)/kernel/video/fonts/Makefile
include $(TOPDIR)/kernel/video/color/Makefile
include $(TOPDIR)/kernel/video/console/Makefile
include $(TOPDIR)/kernel/video/draw/Makefile
include $(TOPDIR)/kernel/video/window/Makefile
target-kernel-video += $(O)/kernel/video/selftest.c.o
target-kernel-video += $(target-kernel-video-window)
$(O)/kernel/video/builtin.a: $(target-kernel-video)
target-kernel += $(O)/kernel/video/builtin.a
