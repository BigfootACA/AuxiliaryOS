include $(TOPDIR)/kernel/tests/network/Makefile
include $(TOPDIR)/kernel/tests/mm/Makefile
include $(TOPDIR)/kernel/tests/video/Makefile
include $(TOPDIR)/kernel/tests/fs/Makefile
include $(TOPDIR)/kernel/tests/kernel/Makefile
include $(TOPDIR)/kernel/tests/task/Makefile
include $(TOPDIR)/kernel/tests/drivers/Makefile
include $(TOPDIR)/kernel/tests/virt/Makefile
include $(TOPDIR)/kernel/tests/ipc/Makefile
target-kernel-tests += $(O)/kernel/tests/selftest.c.o
target-kernel-tests += $(target-kernel-tests-network)
target-kernel-tests += $(target-kernel-tests-mm)
target-kernel-tests += $(target-kernel-tests-video)
target-kernel-tests += $(target-kernel-tests-fs)
target-kernel-tests += $(target-kernel-tests-kernel)
target-kernel-tests += $(target-kernel-tests-task)
target-kernel-tests += $(target-kernel-tests-drivers)
target-kernel-tests += $(target-kernel-tests-virt)
target-kernel-tests += $(target-kernel-tests-ipc)
include $(TOPDIR)/kernel/tests/kernel/kexec-selftest/Makefile
target-kernel-tests += $(target-kernel-tests-kernel-kexec)
include $(TOPDIR)/kernel/tests/kernel/handoff-selftest/Makefile
target-kernel-tests += $(target-kernel-tests-kernel-handoff)
$(O)/kernel/tests/builtin.a: $(target-kernel-tests)
target-kernel += $(O)/kernel/tests/builtin.a
