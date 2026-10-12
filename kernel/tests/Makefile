include $(TOPDIR)/kernel/tests/video/Makefile
target-kernel-tests += $(O)/kernel/tests/selftest.c.o
target-kernel-tests += $(O)/kernel/tests/mm/arm64-stage1-selftest.c.o
target-kernel-tests += $(target-kernel-tests-video)
include $(TOPDIR)/kernel/tests/kernel/kexec-selftest/Makefile
target-kernel-tests += $(target-kernel-tests-kernel-kexec)
include $(TOPDIR)/kernel/tests/kernel/handoff-selftest/Makefile
target-kernel-tests += $(target-kernel-tests-kernel-handoff)
$(O)/kernel/tests/builtin.a: $(target-kernel-tests)
target-kernel += $(O)/kernel/tests/builtin.a
