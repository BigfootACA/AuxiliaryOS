include $(TOPDIR)/kernel/tests/network/Makefile
include $(TOPDIR)/kernel/tests/mm/Makefile
include $(TOPDIR)/kernel/tests/video/Makefile
include $(TOPDIR)/kernel/tests/fs/Makefile
include $(TOPDIR)/kernel/tests/kernel/Makefile
include $(TOPDIR)/kernel/tests/task/Makefile
include $(TOPDIR)/kernel/tests/drivers/Makefile
include $(TOPDIR)/kernel/tests/virt/Makefile
include $(TOPDIR)/kernel/tests/ipc/Makefile
include $(TOPDIR)/kernel/tests/firmware/Makefile
target-kernel-tests += $(O)/kernel/tests/selftest.c.o
ifeq ($(CONFIG_SELFTEST),y)
target-kernel-tests += $(O)/kernel/tests/video/window-seat-ime-selftest.c.o
target-kernel-tests += $(if $(CONFIG_KIFS_BUILTIN),$(O)/kernel/tests/fs/kifs-builtin-selftest.c.o)
target-kernel-tests += $(if $(CONFIG_F2FS_FS),$(O)/kernel/tests/fs/f2fs-resize-selftest.c.o)
ifeq ($(TEST_FIXTURES),1)
target-kernel-tests += $(if $(CONFIG_F2FS_FS),$(O)/kernel/tests/fs/userdata-resize-fixture.c.o)
endif
target-kernel-tests += $(target-kernel-tests-gunyah)
target-kernel-tests += $(O)/kernel/tests/drivers/wakeup-selftest.c.o
target-kernel-tests += $(O)/kernel/tests/drivers/device-pm-selftest.c.o
target-kernel-tests += $(O)/kernel/tests/drivers/sensor-core-selftest.c.o
target-kernel-tests += $(O)/kernel/tests/drivers/sensor-threshold-selftest.c.o
target-kernel-tests += $(O)/kernel/tests/drivers/sensor-ipcbus-selftest.c.o
target-kernel-tests += $(O)/kernel/tests/fixtures/sensor-sim.c.o

# Keep the SCM policy fixtures available in reduced Qualcomm configurations.
ifneq ($(CONFIG_FULL_SELFTEST),y)
ifeq ($(CONFIG_QCOM_SOC),y)
target-kernel-tests += $(O)/kernel/tests/drivers/qcom-scm-dload-selftest.c.o
target-kernel-tests += $(O)/kernel/tests/drivers/qcom-scm-selftest.c.o
target-kernel-tests += $(O)/kernel/tests/drivers/qcom-scm-boot-selftest.c.o
endif
endif
target-kernel-tests += $(O)/kernel/tests/task/ns-core-selftest.c.o
target-kernel-tests += $(O)/kernel/tests/task/ns-lifetime-selftest.c.o
target-kernel-tests += $(O)/kernel/tests/task/userns-selftest.c.o
target-kernel-tests += $(O)/kernel/tests/virt/run-seq-bound-selftest.c.o
target-kernel-tests += $(O)/kernel/tests/virt/teardown-gate-selftest.c.o
target-kernel-tests += $(O)/kernel/tests/virt/ioevent-ref-selftest.c.o
ifneq ($(filter x86_64,$(ARCH)),)
target-kernel-tests += $(O)/kernel/tests/drivers/x86-rtc-selftest.c.o
endif
target-kernel-tests += $(O)/kernel/tests/kernel/tty-console-policy-selftest.c.o
target-kernel-tests += $(O)/kernel/tests/kernel/irq-action-race-selftest.c.o
target-kernel-tests += $(O)/kernel/tests/kernel/float16-selftest.c.o
target-flags-kernel-tests-kernel-float16-selftest.c.o += -I$(TOPDIR)/libc
target-kernel-tests += $(O)/kernel/tests/task/fd-flags-selftest.c.o
target-kernel-tests += $(O)/kernel/tests/task/exec-selftest.c.o
ifneq ($(filter $(ARCH),arm arm64),)
target-kernel-tests += $(O)/kernel/tests/kernel/arm-smccc-selftest.c.o
endif
ifeq ($(ARCH),arm64)
target-kernel-tests += $(O)/kernel/tests/kernel/arm64-reloc-selftest.c.o
endif
target-kernel-tests += $(O)/kernel/tests/kernel/atomic-sleep-selftest.c.o
ifneq ($(filter riscv64 riscv32,$(ARCH)),)
target-kernel-tests += $(O)/kernel/tests/kernel/riscv-timebase-selftest.c.o
target-kernel-tests += $(O)/kernel/tests/kernel/riscv-user-return-selftest.c.o
endif
ifeq ($(ARCH),riscv64)
target-kernel-tests += $(O)/kernel/tests/kernel/riscv-task-irq-selftest.c.o
endif
ifneq ($(filter riscv64 riscv32,$(ARCH)),)
target-kernel-tests += $(O)/kernel/tests/kernel/riscv-reset-selftest.c.o
endif
endif
ifneq ($(ARCH),x86_64)
ifeq ($(CONFIG_EFI_STORAGE_PASSTHRU_SELFTEST),y)
target-kernel-tests += $(O)/kernel/tests/task/efi-storage-passthru-selftest.c.o
endif
endif
target-kernel-tests += $(if $(CONFIG_FULL_SELFTEST),$(target-kernel-tests-network))
ifeq ($(CONFIG_MM_SELFTEST),y)
target-kernel-tests += $(target-kernel-tests-mm)
endif
ifeq ($(CONFIG_FULL_SELFTEST),y)
target-kernel-tests += $(target-kernel-tests-video)
target-kernel-tests += $(target-kernel-tests-fs)
target-kernel-tests += $(target-kernel-tests-kernel)
target-kernel-tests += $(target-kernel-tests-task)
target-kernel-tests += $(target-kernel-tests-firmware)
target-kernel-tests += $(target-kernel-tests-drivers)
target-kernel-tests += $(target-kernel-tests-virt)
target-kernel-tests += $(target-kernel-tests-ipc)
else ifeq ($(CONFIG_SCHED_SELFTEST),y)
target-kernel-tests += $(O)/kernel/tests/task/task-selftest/builtin.a
endif
include $(TOPDIR)/kernel/tests/kernel/kexec-selftest/Makefile
target-kernel-tests += $(if $(CONFIG_FULL_SELFTEST),$(target-kernel-tests-kernel-kexec))
include $(TOPDIR)/kernel/tests/kernel/handoff-selftest/Makefile
target-kernel-tests += $(if $(CONFIG_FULL_SELFTEST),$(target-kernel-tests-kernel-handoff))
ifeq ($(CONFIG_SELFTEST),y)
ifeq ($(CONFIG_QCOM_SOC),y)
target-kernel-tests += $(O)/kernel/tests/drivers/qcom-bam-selftest.c.o
target-kernel-tests += $(O)/kernel/tests/drivers/qcom-serial-dt-selftest.c.o
endif
endif
$(O)/kernel/tests/builtin.a: $(target-kernel-tests)
target-kernel += $(O)/kernel/tests/builtin.a
