include $(TOPDIR)/kernel/tty/core/Makefile
include $(TOPDIR)/kernel/tty/pty/Makefile
target-kernel-tty += $(target-kernel-tty-core)
target-kernel-tty += $(target-kernel-tty-pty)
$(O)/kernel/tty/builtin.a: $(target-kernel-tty)
target-kernel += $(O)/kernel/tty/builtin.a
