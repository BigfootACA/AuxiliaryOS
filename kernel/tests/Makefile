include $(TOPDIR)/kernel/tests/video/Makefile
target-kernel-tests += $(O)/kernel/tests/selftest.c.o
target-kernel-tests += $(target-kernel-tests-video)
$(O)/kernel/tests/builtin.a: $(target-kernel-tests)
target-kernel += $(O)/kernel/tests/builtin.a
