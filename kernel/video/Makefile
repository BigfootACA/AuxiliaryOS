include $(TOPDIR)/kernel/video/fonts/Makefile
include $(TOPDIR)/kernel/video/color/Makefile
include $(TOPDIR)/kernel/video/console/Makefile
include $(TOPDIR)/kernel/video/draw/Makefile
target-kernel-video += $(O)/kernel/video/selftest.c.o
target-kernel-video += $(O)/kernel/video/window.c.o
$(O)/kernel/video/builtin.a: $(target-kernel-video)
target-kernel += $(O)/kernel/video/builtin.a
